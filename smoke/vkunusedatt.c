/*
 * vkunusedatt <libvulkan.1.dylib>: check draws whose pipeline names other
 * attachments than the render pass has, which
 * VK_EXT_dynamic_rendering_unused_attachments allows and D3D12 does under
 * vkd3d-proton. Metal wants both to name the same color attachments, so
 * KosmicKrisp then draws with a second pipeline that names those of the pass.
 * It compiles it at the first such draw.
 *
 * Every case clears the attachments its pass has, each to a red of its own,
 * covers 16x16 texels with a triangle whose fragment shader writes another
 * red to each of three color attachments, and compares the texels. The cases:
 *
 *   extra           the pass has a color attachment the pipeline does not name
 *   integer         as extra, and the attachment has an integer format, while
 *                   the shader writes a float to it
 *   missing         it lacks one the pipeline names, with blending, which
 *                   reads the attachments
 *   both            both at once
 *   none            it has no attachment; the draw's samples are counted
 *   depth           it has no depth and stencil attachment, and the pipeline's
 *                   tests, static state, would drop everything
 *   depth-dynamic   the same tests as dynamic state
 *   depth-switch    it has a depth attachment; a pipeline that does not name it
 *                   draws, and then one that does, whose test drops everything
 *   depth-write     as depth, with a shader that writes depth, drops the left
 *                   half and counts its invocations; the samples are counted
 *   indirect        as missing, with an indirect-count draw of enough slots for
 *                   KosmicKrisp's indirect command buffers
 *   statistics      as missing, with the shader invocations counted
 *   suspend         as missing, with a draw before and one after the pass is
 *                   suspended and resumed
 *   resolve         as missing, with 4 samples that the pass resolves
 *   coverage        the pass lacks color attachment 0, whose alpha of a half
 *                   gives the coverage of the others with 4 samples
 *
 * Prints a line per case with the time vkCreateGraphicsPipelines and the
 * recording of the draws took, the second pipeline's compile included. A
 * driver without the extension fails, but the cases run on it all the same.
 *
 * Exits with 2 as soon as a case cannot run, a failed setup, submit or wait
 * included, or when the watchdog ends it, else with 1 when a case left a wrong
 * texel or count or the extension is missing, 0 otherwise. Build it against
 * the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vksplit.vert.h"
#include "vkunusedatt.frag.h"
#include "vkunusedattdepth.frag.h"

#define SIZE 16
#define TEXELS (SIZE * SIZE)
#define COLORS 3
#define COLOR_FORMAT VK_FORMAT_R8G8B8A8_UNORM
/* Of color attachment INTEGER in the integer case */
#define INTEGER_FORMAT VK_FORMAT_R8G8B8A8_UINT
#define INTEGER 1
#define DEPTH_FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
/* At least KK_ICB_MIN_DRAWS */
#define INDIRECT_DRAWS 1024
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkEnumerateDeviceExtensionProperties)                                                        \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkGetBufferDeviceAddress)                                                                    \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkCreateImageView)                                                                           \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdDrawIndirectCount)                                                                      \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdSetDepthCompareOp)                                                                      \
    X(vkCmdSetDepthTestEnable)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum depth_mode
{
    DEPTH_NONE,
    DEPTH_STATIC,
    DEPTH_DYNAMIC,
    DEPTH_SWITCH,
    DEPTH_WRITE,
};

enum draw_mode
{
    DRAW_ONCE,
    DRAW_INDIRECT,
    DRAW_SUSPEND,
};

enum query_mode
{
    QUERY_NONE,
    QUERY_SAMPLES,
    QUERY_INVOCATIONS,
};

/* pipeline and pass are masks of the color attachments each has. */
struct test
{
    const char *name;
    uint32_t pipeline, pass;
    bool blend;
    enum depth_mode depth;
    enum draw_mode draw;
    enum query_mode query;
    uint32_t samples;
    bool coverage;
    bool integer;
};

static const struct test tests[] = {
    { .name = "extra", .pipeline = 1, .pass = 3, .samples = 1 },
    { .name = "integer", .pipeline = 1, .pass = 3, .samples = 1, .integer = true },
    { .name = "missing", .pipeline = 7, .pass = 5, .blend = true, .samples = 1 },
    { .name = "both", .pipeline = 3, .pass = 6, .blend = true, .samples = 1 },
    { .name = "none", .pipeline = 3, .query = QUERY_SAMPLES, .samples = 1 },
    { .name = "depth", .pipeline = 1, .pass = 1, .depth = DEPTH_STATIC, .samples = 1 },
    { .name = "depth-dynamic", .pipeline = 1, .pass = 1, .depth = DEPTH_DYNAMIC, .samples = 1 },
    { .name = "depth-switch",
      .pipeline = 1,
      .pass = 1,
      .blend = true,
      .depth = DEPTH_SWITCH,
      .samples = 1 },
    { .name = "depth-write",
      .pipeline = 1,
      .pass = 1,
      .depth = DEPTH_WRITE,
      .query = QUERY_SAMPLES,
      .samples = 1 },
    { .name = "indirect",
      .pipeline = 7,
      .pass = 5,
      .blend = true,
      .draw = DRAW_INDIRECT,
      .samples = 1 },
    { .name = "statistics",
      .pipeline = 7,
      .pass = 5,
      .blend = true,
      .query = QUERY_INVOCATIONS,
      .samples = 1 },
    { .name = "suspend",
      .pipeline = 7,
      .pass = 5,
      .blend = true,
      .draw = DRAW_SUSPEND,
      .samples = 1 },
    { .name = "resolve", .pipeline = 7, .pass = 5, .blend = true, .samples = 4 },
    { .name = "coverage", .pipeline = 7, .pass = 6, .samples = 4, .coverage = true },
};

/* The red a pass clears each color attachment to and a draw writes to it */
static const float clear_red[COLORS] = { 0.05f, 0.15f, 0.25f };
static const float draw_red[COLORS] = { 0.3f, 0.5f, 0.7f };

struct push
{
    float color[4];
    float z;
    float pad;
    uint64_t counter;
};

/* What the host and the GPU share */
struct shared
{
    uint8_t texels[COLORS][SIZE][SIZE][4];
    VkDrawIndirectCommand draws[INDIRECT_DRAWS];
    uint32_t draw_count;
    uint32_t invocations;
};

struct target
{
    VkImage image;
    VkImageView view;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkPipelineLayout layout;
static VkQueryPool sample_pool, invocation_pool;
static VkBuffer buffer;
static VkDeviceAddress buffer_address;
static struct shared *shared;
static struct target colors[COLORS], ms_colors[COLORS], integer_color, depth;
static bool has_extension;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkunusedatt: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkunusedatt: no result within the watchdog's limit\n";

    (void)sig;
    write(STDOUT_FILENO, text, sizeof(text) - 1);
    _exit(2);
}

static double now_ms(void)
{
    return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e6;
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateFlagsInfo address = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                          .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .pNext = &address,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vkunusedatt: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool find_extension(void)
{
    static VkExtensionProperties extensions[512];
    uint32_t count = 512, i;
    VkResult res;

    res = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions);
    if (res != VK_INCOMPLETE && !ok(res, "vkEnumerateDeviceExtensionProperties")) return false;
    for (i = 0; i < count; i++)
        if (!strcmp(extensions[i].extensionName,
                    VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME))
            has_extension = true;
    if (!has_extension)
        printf("vkunusedatt: the driver does not have %s\n",
               VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME);
    return true;
}

static bool create_device(void)
{
    static const char *const extension = VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceDynamicRenderingUnusedAttachmentsFeaturesEXT unused = {
        .sType =
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_FEATURES_EXT,
        .dynamicRenderingUnusedAttachments = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &features13,
        .drawIndirectCount = VK_TRUE,
        .bufferDeviceAddress = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .fragmentStoresAndAtomics = VK_TRUE,
                                          .multiDrawIndirect = VK_TRUE,
                                          .occlusionQueryPrecise = VK_TRUE,
                                          .pipelineStatisticsQuery = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features12,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .ppEnabledExtensionNames = &extension,
                                .pEnabledFeatures = &features };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkQueryPoolCreateInfo queries = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                      .queryType = VK_QUERY_TYPE_OCCLUSION,
                                      .queryCount = 1 };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkunusedatt: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkunusedatt: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (!find_extension()) return false;
    if (has_extension)
    {
        features13.pNext = &unused;
        info.enabledExtensionCount = 1;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkunusedatt: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    pool.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    if (!ok(vkCreateQueryPool(device, &queries, NULL, &sample_pool), "vkCreateQueryPool"))
        return false;
    queries.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
    queries.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
    return ok(vkCreateQueryPool(device, &queries, NULL, &invocation_pool), "vkCreateQueryPool") &&
           ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool");
}

static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(struct shared),
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                         VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT };
    VkBufferDeviceAddressInfo address = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&shared), "vkMapMemory"))
        return false;
    address.buffer = buffer;
    buffer_address = vkGetBufferDeviceAddress(device, &address);
    return true;
}

static bool create_target(VkFormat format, uint32_t samples, struct target *target)
{
    bool is_depth = format == DEPTH_FORMAT;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = (VkSampleCountFlagBits)samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                 : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = { is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                       : VK_IMAGE_ASPECT_COLOR_BIT,
                              0, 1, 0, 1 }
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &target->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, target->image, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, target->image, memory, 0), "vkBindImageMemory"))
        return false;
    view.image = target->image;
    return ok(vkCreateImageView(device, &view, NULL, &target->view), "vkCreateImageView");
}

static bool create_layout(void)
{
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                  sizeof(struct push) };
    VkPipelineLayoutCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .pushConstantRangeCount = 1,
                                        .pPushConstantRanges = &range };

    return ok(vkCreatePipelineLayout(device, &info, NULL, &layout), "vkCreatePipelineLayout");
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* The pipeline of <t>. With <names_depth> it names a depth and stencil
 * attachment, and its tests let nothing pass. */
static bool create_pipeline(const struct test *t, bool names_depth, VkPipeline *pipeline)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" }
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport viewport = { 0, 0, SIZE, SIZE, 0, 1 };
    VkRect2D scissor = { { 0, 0 }, { SIZE, SIZE } };
    VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = (VkSampleCountFlagBits)t->samples,
        .alphaToCoverageEnable = t->coverage
    };
    VkStencilOpState stencil = { .compareOp = VK_COMPARE_OP_NEVER,
                                 .compareMask = 0xff,
                                 .writeMask = 0xff };
    VkPipelineDepthStencilStateCreateInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = names_depth,
        .depthWriteEnable = names_depth,
        .depthCompareOp = VK_COMPARE_OP_NEVER,
        .stencilTestEnable = names_depth && t->depth != DEPTH_SWITCH,
        .front = stencil,
        .back = stencil
    };
    VkPipelineColorBlendAttachmentState blend[COLORS];
    VkPipelineColorBlendStateCreateInfo blends = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = COLORS,
        .pAttachments = blend
    };
    VkDynamicState states[] = { VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
                                VK_DYNAMIC_STATE_DEPTH_COMPARE_OP };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = t->depth == DEPTH_DYNAMIC || t->depth == DEPTH_SWITCH ? 2 : 0,
        .pDynamicStates = states
    };
    VkFormat formats[COLORS];
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = COLORS,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = names_depth ? DEPTH_FORMAT : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat = names_depth ? DEPTH_FORMAT : VK_FORMAT_UNDEFINED
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewports,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth_stencil,
                                          .pColorBlendState = &blends,
                                          .pDynamicState = &dynamic,
                                          .layout = layout };
    uint32_t i;

    for (i = 0; i < COLORS; i++)
    {
        formats[i] = t->pipeline & (1u << i) ? COLOR_FORMAT : VK_FORMAT_UNDEFINED;
        blend[i] =
            (VkPipelineColorBlendAttachmentState){ .blendEnable = t->blend,
                                                   .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .colorBlendOp = VK_BLEND_OP_ADD,
                                                   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .alphaBlendOp = VK_BLEND_OP_ADD,
                                                   .colorWriteMask = 0xf };
    }
    if (!create_module(vksplit_vert, sizeof(vksplit_vert), &stages[0].module)) return false;
    if (t->depth == DEPTH_WRITE
            ? !create_module(vkunusedattdepth_frag, sizeof(vkunusedattdepth_frag),
                             &stages[1].module)
            : !create_module(vkunusedatt_frag, sizeof(vkunusedatt_frag), &stages[1].module))
        return false;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

/* The single-sample color attachment <i> of <t> */
static const struct target *color_target(const struct test *t, uint32_t i)
{
    return t->integer && i == INTEGER ? &integer_color : &colors[i];
}

static void begin_pass(VkCommandBuffer cmd, const struct test *t, VkRenderingFlags flags)
{
    VkRenderingAttachmentInfo attachments[COLORS];
    VkRenderingAttachmentInfo depth_attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth.view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.depthStencil.depth = 1.0f
    };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .flags = flags,
                             .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                             .layerCount = 1,
                             .colorAttachmentCount = COLORS,
                             .pColorAttachments = attachments,
                             .pDepthAttachment =
                                 t->depth == DEPTH_SWITCH ? &depth_attachment : NULL,
                             .pStencilAttachment =
                                 t->depth == DEPTH_SWITCH ? &depth_attachment : NULL };
    uint32_t i;

    for (i = 0; i < COLORS; i++)
    {
        VkRenderingAttachmentInfo *a = &attachments[i];

        *a = (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                          .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                          .clearValue.color.float32 = { clear_red[i], 0, 0, 0 } };
        if (!(t->pass & (1u << i))) continue;
        a->imageView = color_target(t, i)->view;
        if (t->integer && i == INTEGER)
            a->clearValue.color.uint32[0] = (uint32_t)(clear_red[i] * 255.0f);
        if (t->samples > 1)
        {
            a->imageView = ms_colors[i].view;
            a->resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
            a->resolveImageView = colors[i].view;
            a->resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
    }
    vkCmdBeginRendering(cmd, &info);
}

static void draw(VkCommandBuffer cmd, const struct test *t, VkPipeline pipeline)
{
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    if (t->draw == DRAW_INDIRECT)
        vkCmdDrawIndirectCount(cmd, buffer, offsetof(struct shared, draws), buffer,
                               offsetof(struct shared, draw_count), INDIRECT_DRAWS,
                               sizeof(VkDrawIndirectCommand));
    else
        vkCmdDraw(cmd, 3, 1, 0, 0);
}

static void to_general(VkCommandBuffer cmd)
{
    VkImageMemoryBarrier barriers[2 * COLORS + 2];
    uint32_t i;

    for (i = 0; i < 2 * COLORS + 2; i++)
        barriers[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = i < COLORS        ? colors[i].image
                     : i < 2 * COLORS  ? ms_colors[i - COLORS].image
                     : i == 2 * COLORS ? integer_color.image
                                       : depth.image,
            .subresourceRange = { i <= 2 * COLORS
                                      ? VK_IMAGE_ASPECT_COLOR_BIT
                                      : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
                                  0, 1, 0, 1 }
        };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2 * COLORS + 2,
                         barriers);
}

static void read_back(VkCommandBuffer cmd, const struct test *t)
{
    VkMemoryBarrier rendered = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                 .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                 .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                             .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    uint32_t i;

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         1, &rendered, 0, NULL, 0, NULL);
    for (i = 0; i < COLORS; i++)
    {
        VkBufferImageCopy copy = { .bufferOffset = offsetof(struct shared, texels) +
                                                   i * sizeof(shared->texels[0]),
                                   .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                   .imageExtent = { SIZE, SIZE, 1 } };
        if (t->pass & (1u << i))
            vkCmdCopyImageToBuffer(cmd, color_target(t, i)->image, VK_IMAGE_LAYOUT_GENERAL, buffer,
                                   1, &copy);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &host, 0, NULL, 0, NULL);
}

/* Runs <t> and gives the milliseconds its draws took to record. */
static bool run(const struct test *t, VkPipeline pipeline, VkPipeline first, double *record_ms)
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
    VkQueryPool pool = t->query == QUERY_SAMPLES ? sample_pool : invocation_pool;
    struct push push = { .color = { 0, 0, 0, t->coverage ? 0.5f : 1.0f },
                         .z = 0.5f,
                         .counter = buffer_address + offsetof(struct shared, invocations) };
    VkCommandBuffer cmd;
    VkFence fence;
    double start;

    if (!ok(vkAllocateCommandBuffers(device, &allocate_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    to_general(cmd);
    if (t->query) vkCmdResetQueryPool(cmd, pool, 0, 1);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
    if (t->depth == DEPTH_DYNAMIC || t->depth == DEPTH_SWITCH)
    {
        vkCmdSetDepthTestEnable(cmd, VK_TRUE);
        vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_NEVER);
    }
    begin_pass(cmd, t, t->draw == DRAW_SUSPEND ? VK_RENDERING_SUSPENDING_BIT : 0);
    if (t->query)
        vkCmdBeginQuery(cmd, pool, 0,
                        t->query == QUERY_SAMPLES ? VK_QUERY_CONTROL_PRECISE_BIT : 0);
    start = now_ms();
    if (first) draw(cmd, t, first);
    draw(cmd, t, pipeline);
    *record_ms = now_ms() - start;
    if (t->query) vkCmdEndQuery(cmd, pool, 0);
    vkCmdEndRendering(cmd);
    if (t->draw == DRAW_SUSPEND)
    {
        begin_pass(cmd, t, VK_RENDERING_RESUMING_BIT);
        draw(cmd, t, pipeline);
        vkCmdEndRendering(cmd);
    }
    read_back(cmd, t);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence"))
        return false;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    return ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences");
}

/* The range of red that <t> leaves in a texel of column <x> of color
 * attachment <i>, which the pass has. */
static void expected_red(const struct test *t, uint32_t i, uint32_t x, float *min, float *max)
{
    bool drawn = (t->pipeline & (1u << i)) && !(t->depth == DEPTH_WRITE && x < SIZE / 2);
    float red = clear_red[i];

    if (drawn && t->coverage)
    {
        /* One to three of four samples */
        *min = red + (draw_red[i] - red) * 0.2f;
        *max = red + (draw_red[i] - red) * 0.8f;
        return;
    }
    if (drawn && t->blend)
        red += draw_red[i] * (t->draw == DRAW_SUSPEND ? 2 : 1);
    else if (drawn)
        red = draw_red[i];
    if (red > 1.0f) red = 1.0f;
    *min = red - 0.01f;
    *max = red + 0.01f;
}

static bool check_count(const char *test, const char *what, uint64_t got, uint64_t want)
{
    if (got == want) return true;
    printf("vkunusedatt: %s: %llu %s, not %llu\n", test, (unsigned long long)got, what,
           (unsigned long long)want);
    return false;
}

static bool compare(const struct test *t)
{
    bool good = true;
    uint64_t count = 0;
    uint32_t i, x, y;

    for (i = 0; i < COLORS; i++)
    {
        uint32_t wrong = 0;
        char first[96] = "";

        if (!(t->pass & (1u << i))) continue;
        for (y = 0; y < SIZE; y++)
            for (x = 0; x < SIZE; x++)
            {
                float got = (float)shared->texels[i][y][x][0] / 255.0f, min, max;

                expected_red(t, i, x, &min, &max);
                if (got >= min && got <= max) continue;
                if (!wrong++)
                    snprintf(first, sizeof(first), "%u,%u: red %.3f, not %.3f to %.3f", x, y, got,
                             min, max);
            }
        if (!wrong) continue;
        printf("vkunusedatt: %s: color attachment %u: %u texels wrong; first at %s\n", t->name, i,
               wrong, first);
        good = false;
    }
    if (t->query)
    {
        VkQueryPool pool = t->query == QUERY_SAMPLES ? sample_pool : invocation_pool;

        if (!ok(vkGetQueryPoolResults(device, pool, 0, 1, sizeof(count), &count, sizeof(count),
                                      VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                "vkGetQueryPoolResults"))
            return false;
        good &= check_count(t->name,
                            t->query == QUERY_SAMPLES ? "samples passed" : "shader invocations",
                            count, t->depth == DEPTH_WRITE ? TEXELS / 2 : TEXELS);
    }
    if (t->depth == DEPTH_WRITE)
        good &= check_count(t->name, "invocations wrote the buffer", shared->invocations, TEXELS);
    return good;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkunusedatt",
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
        printf("vkunusedatt: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkunusedatt: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkunusedatt: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_buffer() || !create_layout() ||
        !create_target(DEPTH_FORMAT, 1, &depth) ||
        !create_target(INTEGER_FORMAT, 1, &integer_color))
        return 2;
    for (i = 0; i < COLORS; i++)
        if (!create_target(COLOR_FORMAT, 1, &colors[i]) ||
            !create_target(COLOR_FORMAT, 4, &ms_colors[i]))
            return 2;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        const struct test *t = &tests[i];
        VkPipeline pipeline, first = VK_NULL_HANDLE;
        double create_ms, record_ms;

        memset(shared, 0, sizeof(*shared));
        shared->draws[0] = (VkDrawIndirectCommand){ 3, 1, 0, 0 };
        shared->draw_count = 1;
        create_ms = now_ms();
        if (!create_pipeline(t, t->depth != DEPTH_NONE, &pipeline)) return 2;
        create_ms = now_ms() - create_ms;
        if (t->depth == DEPTH_SWITCH && !create_pipeline(t, false, &first)) return 2;
        if (!run(t, pipeline, first, &record_ms)) return 2;
        if (compare(t))
            printf("vkunusedatt: %s: ok, %.1f ms to create the pipeline, %.1f ms to record\n",
                   t->name, create_ms, record_ms);
        else
            failed++;
    }
    if (failed)
        printf("vkunusedatt: FAIL, %d cases failed\n", failed);
    else if (!has_extension)
        printf("vkunusedatt: FAIL, no extension\n");
    else
        printf("vkunusedatt: PASS\n");
    /* The process exits without destroying anything. */
    return failed || !has_extension ? 1 : 0;
}
