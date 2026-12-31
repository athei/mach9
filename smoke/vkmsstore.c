/*
 * vkmsstore <libvulkan.1.dylib>: check that a render pass that resolves
 * attachments of 8 samples stores the right samples. A Metal render pass that
 * loads such attachments, draws to them and resolves some of them now and then
 * stores a block of 4x4 pixels wrong where the image ends within a tile, and
 * only what reads the samples later shows it. KosmicKrisp resolves them with a
 * shader instead (KK_WORKAROUND_29), unless its Metal pass loads nothing.
 *
 * Every case draws the same to the same images over and over, for a fixed
 * time and at least a number of rounds, and compares the resolved texels with those of
 * the round before. A pass that clears its attachments itself does not show the
 * fault, so the first two cases clear them in passes of their own. The fault
 * hits a few of a thousand rounds. The cases:
 *
 *   load   a pass stores and resolves its attachments, and one without draws
 *          loads one of them and resolves it again
 *   split  a barrier inside a pass that resolves its attachments and does not
 *          store them, for which KosmicKrisp ends the encoder, so it has to
 *          store them and load them again
 *   cleared  a pass that clears its attachments and draws after a barrier, and
 *          again after another one. KosmicKrisp ends the encoder at each, so
 *          only the first encoder loads nothing. The second stores what the
 *          third loads.
 *   suspended  the same, but each part suspends the pass and the next resumes it
 *
 * Exits 0 if all rounds of every case give the same texels, 1 if not, and 2 if
 * a case could not run or did not get through enough rounds in time.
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

#include "vkmsstore.frag.h"
#include "vksplit.vert.h"

/* The images end within a tile and within a block of 4x4 pixels. */
#define WIDTH 74
#define HEIGHT 63
#define TEXELS (WIDTH * HEIGHT)
#define SAMPLES VK_SAMPLE_COUNT_8_BIT
#define COLORS 3
#define RESOLVED 2
#define DEPTH_FORMAT VK_FORMAT_D16_UNORM
#define DEPTH COLORS
#define CASE_MS 1000.0
/* In the first two cases the fault first showed after 240 rounds on average, and
 * after 1194 at the latest. It is rarer in the others: 7 and 4 of 8000 rounds. */
#define MIN_ROUNDS 2000
#define MIN_ROUNDS_CLEARED 4000
#define WAIT_NS 3000000000ull
/* Above all cases, also beside other work on the GPU, and one wait, so work that
 * does not end is reported as such. It also ends a run that does not get to its
 * rounds. */
#define WATCHDOG_SECONDS 40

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
    X(vkCreateImageView)                                                                           \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateCommandPool)                                                                         \
    X(vkResetCommandPool)                                                                          \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetScissor)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct test
{
    const char *name;
    bool split;
    bool clears; /* the pass clears its attachments, and has three parts */
    bool suspends;
};

static const struct test tests[] = {
    { .name = "load" },
    { .name = "split", .split = true },
    { .name = "cleared", .clears = true },
    { .name = "suspended", .clears = true, .suspends = true },
};

/* The first RESOLVED colors have a single-sample image to resolve to. */
static const VkFormat formats[COLORS] = { VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM,
                                          VK_FORMAT_R32G32B32A32_UINT };
static const VkClearColorValue clears[COLORS] = {
    { .float32 = { 0.05f, 0.08f, 0.1f, 0.06f } },
    { .float32 = { 0.05f, 0.08f, 0.1f, 0.06f } },
    { .uint32 = { 6000, 7000, 8000, 9000 } },
};

struct texels
{
    uint16_t half_float[TEXELS][4];
    uint8_t unorm[TEXELS][4];
};

struct push
{
    float color[4];
    float z;
};

struct target
{
    VkImage image;
    VkImageView view;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkCommandBuffer cmd;
static VkFence fence;
static VkPipelineLayout layout;
static VkPipeline pipeline;
static VkBuffer buffer;
static struct texels *shared;
static struct target targets[COLORS + 1], resolved[RESOLVED];
/* For the watchdog */
static const char *volatile running = "setup";
static volatile sig_atomic_t rounds_done;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkmsstore: %s failed: %d\n", what, (int)result);
    return false;
}

/* For a signal handler, which must not call printf(). */
static void put(const char *text)
{
    write(STDOUT_FILENO, text, strlen(text));
}

/* A hang shows as few rounds, a slow machine as many. */
static void on_alarm(int sig)
{
    char digits[12] = { 0 };
    size_t i = sizeof(digits) - 1;
    int rounds = rounds_done;

    (void)sig;
    do
        digits[--i] = (char)('0' + rounds % 10);
    while (rounds /= 10);
    put("vkmsstore: ");
    put(running);
    put(": no result within the watchdog's limit, ");
    put(&digits[i]);
    put(" rounds done\n");
    _exit(2);
}

static double now_ms(void)
{
    return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e6;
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
        printf("vkmsstore: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    /* For the barrier inside a pass */
    VkPhysicalDeviceVulkan14Features features14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .dynamicRenderingLocalRead = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &features14,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .sampleRateShading = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .pEnabledFeatures = &features };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, family;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkmsstore: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkmsstore: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (family = 0; family < count; family++)
        if (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (family == count)
    {
        printf("vkmsstore: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = family;
    pool.queueFamilyIndex = family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, family, 0, &queue);
    if (!ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    allocate_info.commandPool = command_pool;
    return ok(vkAllocateCommandBuffers(device, &allocate_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(struct texels),
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    return allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&shared), "vkMapMemory");
}

static bool create_target(VkFormat format, VkSampleCountFlagBits samples, struct target *target)
{
    bool is_depth = format == DEPTH_FORMAT;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { WIDTH, HEIGHT, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = is_depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                 : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                       VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                   .format = format,
                                   .subresourceRange = { is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                  : VK_IMAGE_ASPECT_COLOR_BIT,
                                                         0, 1, 0, 1 } };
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

static bool create_targets(void)
{
    uint32_t i;

    for (i = 0; i < COLORS; i++)
        if (!create_target(formats[i], SAMPLES, &targets[i])) return false;
    for (i = 0; i < RESOLVED; i++)
        if (!create_target(formats[i], VK_SAMPLE_COUNT_1_BIT, &resolved[i])) return false;
    return create_target(DEPTH_FORMAT, SAMPLES, &targets[DEPTH]);
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool create_pipeline(void)
{
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(struct push) };
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &range
    };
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
    VkViewport viewport = { 0, 0, WIDTH, HEIGHT, 0, 1 };
    VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = SAMPLES,
        .sampleShadingEnable = VK_TRUE,
        .minSampleShading = 1.0f
    };
    VkPipelineDepthStencilStateCreateInfo depth_stencil = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS
    };
    VkPipelineColorBlendAttachmentState blend[COLORS];
    VkPipelineColorBlendStateCreateInfo blends = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = COLORS,
        .pAttachments = blend
    };
    VkDynamicState state = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1,
        .pDynamicStates = &state
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = COLORS,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = DEPTH_FORMAT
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
                                          .pDynamicState = &dynamic };
    uint32_t i;

    for (i = 0; i < COLORS; i++)
        blend[i] =
            (VkPipelineColorBlendAttachmentState){ .blendEnable = i < RESOLVED,
                                                   .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .colorBlendOp = VK_BLEND_OP_ADD,
                                                   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .alphaBlendOp = VK_BLEND_OP_ADD,
                                                   .colorWriteMask = 0xf };
    if (!ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout),
            "vkCreatePipelineLayout") ||
        !create_module(vksplit_vert, sizeof(vksplit_vert), &stages[0].module) ||
        !create_module(vkmsstore_frag, sizeof(vkmsstore_frag), &stages[1].module))
        return false;
    info.layout = layout;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
              "vkCreateGraphicsPipelines");
}

static void to_general(void)
{
    VkImageMemoryBarrier barriers[COLORS + 1 + RESOLVED];
    uint32_t i;

    for (i = 0; i < COLORS + 1 + RESOLVED; i++)
        barriers[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = i <= COLORS ? targets[i].image : resolved[i - COLORS - 1].image,
            .subresourceRange = { i == DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT
                                             : VK_IMAGE_ASPECT_COLOR_BIT,
                                  0, 1, 0, 1 }
        };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL,
                         COLORS + 1 + RESOLVED, barriers);
}

static void wait_for_all(void)
{
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                .dstAccessMask =
                                    VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
}

static VkRenderingAttachmentInfo attachment(uint32_t i, VkAttachmentLoadOp load,
                                            VkAttachmentStoreOp store)
{
    VkRenderingAttachmentInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                       .imageView = targets[i].view,
                                       .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                       .loadOp = load,
                                       .storeOp = store };

    if (i == DEPTH)
        info.clearValue.depthStencil.depth = 0.3f;
    else
        info.clearValue.color = clears[i];
    return info;
}

static void begin_rendering(uint32_t count, const VkRenderingAttachmentInfo *colors,
                            const VkRenderingAttachmentInfo *depth, VkRenderingFlags flags)
{
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .flags = flags,
                             .renderArea = { { 0, 0 }, { WIDTH, HEIGHT } },
                             .layerCount = 1,
                             .colorAttachmentCount = count,
                             .pColorAttachments = colors,
                             .pDepthAttachment = depth };

    vkCmdBeginRendering(cmd, &info);
}

/* A pass for each attachment */
static void clear_targets(void)
{
    uint32_t i;

    for (i = 0; i <= COLORS; i++)
    {
        VkRenderingAttachmentInfo target =
            attachment(i, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE);

        begin_rendering(i == DEPTH ? 0 : 1, &target, i == DEPTH ? &target : NULL, 0);
        vkCmdEndRendering(cmd);
    }
    wait_for_all();
}

/* Begins a pass with the first <count> colors that resolves those with an image
 * for it, and that has the depth if it has all of the colors. */
static void begin_pass(uint32_t count, VkAttachmentLoadOp load, VkAttachmentStoreOp store,
                       VkRenderingFlags flags)
{
    VkRenderingAttachmentInfo colors[COLORS];
    VkRenderingAttachmentInfo depth = attachment(DEPTH, load, store);
    uint32_t i;

    for (i = 0; i < count; i++)
    {
        colors[i] = attachment(i, load, store);
        if (i >= RESOLVED) continue;
        colors[i].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        colors[i].resolveImageView = resolved[i].view;
        colors[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    begin_rendering(count, colors, count == COLORS ? &depth : NULL, flags);
}

/* Two draws in each of four rectangles */
static void draw(void)
{
    const uint32_t x = WIDTH / 3, y = HEIGHT / 3;
    const VkRect2D rects[4] = { { { 0, 0 }, { x, y } },
                                { { (int32_t)x, 0 }, { WIDTH - x, y } },
                                { { 0, (int32_t)y }, { x, HEIGHT - y } },
                                { { (int32_t)x, (int32_t)y }, { WIDTH - x, HEIGHT - y } } };
    struct push push = { .z = 0.7f };
    uint32_t i;

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    for (i = 0; i < 8; i++)
    {
        vkCmdSetScissor(cmd, 0, 1, &rects[i / 2]);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
}

static void split_pass(void)
{
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1,
                         &barrier, 0, NULL, 0, NULL);
}

/* Clears in the first part of a pass and draws in the other two. */
static void draw_in_parts(bool suspends)
{
    const VkAttachmentLoadOp load = VK_ATTACHMENT_LOAD_OP_CLEAR;
    const VkAttachmentStoreOp store = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    uint32_t part;

    begin_pass(COLORS, load, store, suspends ? VK_RENDERING_SUSPENDING_BIT : 0);
    for (part = 1; part < 3; part++)
    {
        if (suspends)
        {
            vkCmdEndRendering(cmd);
            begin_pass(COLORS, load, store,
                       VK_RENDERING_RESUMING_BIT | (part < 2 ? VK_RENDERING_SUSPENDING_BIT : 0));
        }
        else
            split_pass();
        draw();
    }
}

static void read_back(void)
{
    uint32_t i;

    for (i = 0; i < RESOLVED; i++)
    {
        VkBufferImageCopy copy = { .bufferOffset = i ? offsetof(struct texels, unorm) : 0,
                                   .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                   .imageExtent = { WIDTH, HEIGHT, 1 } };
        vkCmdCopyImageToBuffer(cmd, resolved[i].image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    }
    wait_for_all();
}

static bool run_round(const struct test *t)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };

    if (!ok(vkResetCommandPool(device, command_pool, 0), "vkResetCommandPool") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    to_general();
    if (t->clears)
        draw_in_parts(t->suspends);
    else
    {
        clear_targets();
        begin_pass(COLORS, VK_ATTACHMENT_LOAD_OP_LOAD,
                   t->split ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE, 0);
        draw();
        if (t->split)
            split_pass();
        else
        {
            vkCmdEndRendering(cmd);
            wait_for_all();
            begin_pass(1, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_DONT_CARE, 0);
        }
    }
    vkCmdEndRendering(cmd);
    wait_for_all();
    read_back();
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences");
}

/* The draws give every pixel other values, the clears all of them the same. */
static bool drawn(const struct test *t, const struct texels *got)
{
    const uint32_t a = 10 * WIDTH + 10, b = 50 * WIDTH + 70;

    if (memcmp(got->half_float[a], got->half_float[b], sizeof(got->half_float[a])) &&
        memcmp(got->unorm[a], got->unorm[b], sizeof(got->unorm[a])))
        return true;
    printf("vkmsstore: %s: the draws left nothing\n", t->name);
    return false;
}

/* Prints the first texel in which <got> differs from <want>. */
static bool same(const struct test *t, uint32_t round, const struct texels *got,
                 const struct texels *want)
{
    uint32_t i;

    if (!memcmp(got, want, sizeof(*got))) return true;
    for (i = 0; i < TEXELS; i++)
        if (memcmp(got->half_float[i], want->half_float[i], sizeof(got->half_float[i])) ||
            memcmp(got->unorm[i], want->unorm[i], sizeof(got->unorm[i])))
            break;
    printf("vkmsstore: %s: round %u differs from the one before, first at %u,%u\n", t->name, round,
           i % WIDTH, i / WIDTH);
    return false;
}

/* False if a round could not run. */
static bool run(const struct test *t, uint32_t *failed)
{
    static struct texels last;
    const uint32_t min_rounds = t->clears ? MIN_ROUNDS_CLEARED : MIN_ROUNDS;
    double end = now_ms() + CASE_MS;
    uint32_t rounds = 0, different = 0;

    rounds_done = 0;
    running = t->name;
    do
    {
        if (!run_round(t) || (!rounds && !drawn(t, shared))) return false;
        if (rounds++ && !same(t, rounds, shared, &last)) different++;
        memcpy(&last, shared, sizeof(last));
        rounds_done = (sig_atomic_t)rounds;
    } while (!different && (rounds < min_rounds || now_ms() < end));
    if (different)
        *failed += 1;
    else
        printf("vkmsstore: %s: ok, %u rounds\n", t->name, rounds);
    return true;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkmsstore",
                              .apiVersion = VK_API_VERSION_1_4 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    uint32_t failed = 0;
    void *loader;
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
        printf("vkmsstore: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkmsstore: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkmsstore: the loader has no %s\n", #name);                                        \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_buffer() || !create_targets() || !create_pipeline()) return 2;

    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
        if (!run(&tests[i], &failed)) return 2;
    if (failed)
        printf("vkmsstore: FAIL, %u cases failed\n", failed);
    else
        printf("vkmsstore: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
