/*
 * vkpassscissors <libvulkan.1.dylib>: check that a render pass keeps drawing
 * when its draws set more scissors than Metal has room for. In a Metal render
 * encoder with several viewports every set of scissors takes as many entries as
 * the encoder has viewports, and Metal ends the process in the draw that fills
 * the 65536th. KosmicKrisp goes on in another encoder before that.
 *
 * Each draw has a pixel of its own, by its first scissor, and writes its number
 * there. A last draw behind all of them covers the target, and the depth test
 * lets it through only where no other draw was. The pass clears its depth and
 * does not store it, so the draw is wrong when the depth does not reach the next
 * encoder. An occlusion query over the pass has to count each sample once. The
 * cases:
 *
 *   one-viewport   more draws than entries, which need no other encoder
 *   two-viewports  33000 draws
 *   16-viewports   4200 draws
 *   multisampled   33000 draws with two viewports to a multisampled target that
 *                  is resolved but not stored
 *   discard        each draw after one with rasterizer discard, which must not
 *                  show
 *   clears         4200 vkCmdClearAttachments in a pass with 16 viewports and
 *                  the views 1 and 2, so the next encoder starts inside a clear,
 *                  which draws to the layer of each view itself: with the views
 *                  of the pass on top, layer 1 would miss it
 *   predicate      four such clears under conditional rendering, which starts
 *                  an encoder in each of them without many scissors
 *   barrier        two-viewports with a store of a vertex shader as one of the
 *                  last draws of the first encoder, a barrier, and a store to
 *                  the same memory as the first draw of the next encoder, which
 *                  has to be the last. An M5 Max orders the two even without a
 *                  barrier between the encoders, so this case does not show
 *                  that the driver has one.
 *
 * Also counts the render encoders Metal makes for each pass: one, or two where
 * one has no room, and one more for each clear under conditional rendering.
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a pixel, a stored value, a query or a number of encoders is wrong, 0
 * otherwise. Build it with -lobjc against the Vulkan headers (-I) the loader was
 * built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <objc/runtime.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>

#include "vkpassscissors.frag.h"
#include "vkpassscissors.vert.h"
#include "vkpassscissorsstore.vert.h"

#define WIDTH 320
#define HEIGHT 220
#define PIXELS (WIDTH * HEIGHT)
#define MAX_LAYERS 3
/* The views of a pass with clears. */
#define VIEW_MASK 0x6u
#define MAX_VIEWPORTS 16
#define COLOR_FORMAT VK_FORMAT_R32_SFLOAT
#define DEPTH_FORMAT VK_FORMAT_D32_SFLOAT
/* What the draw behind all others and a draw that is discarded write. Draws
 * write their number, which starts at 1. */
#define BEHIND 0.5f
#define DISCARDED 0.25f
#define CLEARED 0.125f
/* The vertices of a store, and the turns the first one takes: enough for the
 * second store to overtake it in an encoder without a barrier. 500000 take so
 * long that macOS restarts the GPU. */
#define STORES 768
#define STORE_TURNS 1000
/* The stores come before this draw and the next one. KosmicKrisp starts the
 * next encoder between them. */
#define STORE_DRAW 32743
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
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
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateRenderPass)                                                                          \
    X(vkCreateFramebuffer)                                                                         \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateCommandPool)                                                                         \
    X(vkResetCommandPool)                                                                          \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetViewportWithCount)                                                                   \
    X(vkCmdSetScissorWithCount)                                                                    \
    X(vkCmdSetRasterizerDiscardEnable)                                                             \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBeginRenderPass)                                                                        \
    X(vkCmdEndRenderPass)                                                                          \
    X(vkCmdBeginConditionalRenderingEXT)                                                           \
    X(vkCmdEndConditionalRenderingEXT)                                                             \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier2)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

static const struct test
{
    const char *name;
    uint32_t viewports;
    /* The draws or clears with a pixel of their own. */
    uint32_t draws;
    VkSampleCountFlagBits samples;
    /* How many render encoders the pass takes. */
    uint32_t encoders;
    bool discard;
    bool clears;
    bool predicate;
    bool barrier;
} cases[] = {
    { "one-viewport", 1, 70000, VK_SAMPLE_COUNT_1_BIT, 1, false, false, false, false },
    { "two-viewports", 2, 33000, VK_SAMPLE_COUNT_1_BIT, 2, false, false, false, false },
    { "16-viewports", 16, 4200, VK_SAMPLE_COUNT_1_BIT, 2, false, false, false, false },
    { "multisampled", 2, 33000, VK_SAMPLE_COUNT_4_BIT, 2, false, false, false, false },
    { "discard", 16, 2100, VK_SAMPLE_COUNT_1_BIT, 2, true, false, false, false },
    { "clears", 16, 4200, VK_SAMPLE_COUNT_1_BIT, 2, false, true, false, false },
    { "predicate", 1, 4, VK_SAMPLE_COUNT_1_BIT, 5, false, true, true, false },
    { "barrier", 2, 33000, VK_SAMPLE_COUNT_1_BIT, 2, false, false, false, true },
};

#define CASES (sizeof(cases) / sizeof(cases[0]))

struct draw
{
    float depth;
    float number;
};

struct store
{
    VkDeviceAddress values;
    uint32_t value;
    uint32_t turns;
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
static VkCommandBuffer cmd;
static VkFence fence;
static VkQueryPool occlusion;
static VkPipelineLayout layout;
static VkShaderModule vertex, store_vertex, fragment;
/* The pass and the pipeline of the stores. */
static VkRenderPass store_pass;
static VkPipeline store_pipeline;
/* The colors, by layer. */
static VkBuffer pixel_buffer;
static float *pixel_map;
/* The values of the stores. The first one is also the predicate. */
static VkBuffer value_buffer;
static VkDeviceAddress value_address;
static uint32_t *value_map;

/* The render encoders made so far. */
static uint32_t encoder_count;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkpassscissors: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkpassscissors: no result within the watchdog's limit\n";

    (void)sig;
    write(STDOUT_FILENO, text, sizeof(text) - 1);
    _exit(2);
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateFlagsInfo allocate_flags = { .sType =
                                                     VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                                 .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .pNext = &allocate_flags,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vkpassscissors: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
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
    const char *extension = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
        .conditionalRendering = VK_TRUE
    };
    VkPhysicalDeviceVulkan11Features features11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &conditional,
        .multiview = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &features11,
        .bufferDeviceAddress = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &features12,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .multiViewport = VK_TRUE,
                                          .occlusionQueryPrecise = VK_TRUE,
                                          .vertexPipelineStoresAndAtomics = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension,
                                .pEnabledFeatures = &features };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkpassscissors: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkpassscissors: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkpassscissors: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

typedef id (*encoder_fn)(id, SEL, id);

static void count_calls(Method method)
{
    SEL name = method_getName(method);
    encoder_fn original = (encoder_fn)method_getImplementation(method);
    id (^counted)(id, id) = ^id(id self, id descriptor) {
      /* Metal's validation layer calls the method of the buffer it wraps. */
      static bool inside;
      bool outer = !inside;
      id encoder;

      inside = true;
      if (outer) encoder_count++;
      encoder = original(self, name, descriptor);
      if (outer) inside = false;
      return encoder;
    };

    method_setImplementation(method, imp_implementationWithBlock((id)counted));
}

/* Counts the render encoders KosmicKrisp asks Metal for from here on, whatever
 * classes its command buffers have. */
static bool count_encoders(void)
{
    SEL name = sel_registerName("renderCommandEncoderWithDescriptor:");
    unsigned class_count, method_count, i, j;
    Class *classes = objc_copyClassList(&class_count);
    bool found = false;

    for (i = 0; i < class_count; i++)
    {
        Method *methods = class_copyMethodList(classes[i], &method_count);

        for (j = 0; j < method_count; j++)
            if (method_getName(methods[j]) == name)
            {
                count_calls(methods[j]);
                found = true;
            }
        free(methods);
    }
    free(classes);
    if (!found) printf("vkpassscissors: no Metal class has %s\n", sel_getName(name));
    return found;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* Creates a buffer that is mapped. */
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

/* Creates a render pass whose vertex shaders can wait for the stores of
 * earlier ones, which a pass of vkCmdBeginRendering does not allow. */
static bool create_store_pass(void)
{
    VkAttachmentDescription attachments[2] = {
        { .format = COLOR_FORMAT,
          .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
          .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
          .finalLayout = VK_IMAGE_LAYOUT_GENERAL },
        { .format = DEPTH_FORMAT,
          .samples = VK_SAMPLE_COUNT_1_BIT,
          .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
          .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
          .initialLayout = VK_IMAGE_LAYOUT_GENERAL,
          .finalLayout = VK_IMAGE_LAYOUT_GENERAL }
    };
    VkAttachmentReference color = { 0, VK_IMAGE_LAYOUT_GENERAL };
    VkAttachmentReference depth = { 1, VK_IMAGE_LAYOUT_GENERAL };
    VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                     .colorAttachmentCount = 1,
                                     .pColorAttachments = &color,
                                     .pDepthStencilAttachment = &depth };
    VkSubpassDependency dependency = { .srcStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                       .dstStageMask = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                                       .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                       .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT };
    VkRenderPassCreateInfo info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                    .attachmentCount = 2,
                                    .pAttachments = attachments,
                                    .subpassCount = 1,
                                    .pSubpasses = &subpass,
                                    .dependencyCount = 1,
                                    .pDependencies = &dependency };

    return ok(vkCreateRenderPass(device, &info, NULL, &store_pass), "vkCreateRenderPass");
}

static bool create_objects(void)
{
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo queries = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                      .queryType = VK_QUERY_TYPE_OCCLUSION,
                                      .queryCount = 1 };
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                                  sizeof(struct draw) + sizeof(struct store) };
    VkPipelineLayoutCreateInfo layout_info = { .sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &range };
    VkBufferDeviceAddressInfo address = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };

    if (!ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool") ||
        !create_buffer(MAX_LAYERS * PIXELS * sizeof(float), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                       &pixel_buffer, (void **)&pixel_map) ||
        !create_buffer(STORES * sizeof(uint32_t),
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                           VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT,
                       &value_buffer, (void **)&value_map))
        return false;
    address.buffer = value_buffer;
    value_address = vkGetBufferDeviceAddress(device, &address);
    info.commandPool = command_pool;
    return ok(vkAllocateCommandBuffers(device, &info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreateQueryPool(device, &queries, NULL, &occlusion), "vkCreateQueryPool") &&
           create_module(vkpassscissors_vert, sizeof(vkpassscissors_vert), &vertex) &&
           create_module(vkpassscissorsstore_vert, sizeof(vkpassscissorsstore_vert),
                         &store_vertex) &&
           create_module(vkpassscissors_frag, sizeof(vkpassscissors_frag), &fragment) &&
           ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout),
              "vkCreatePipelineLayout") &&
           create_store_pass();
}

static bool create_pipeline(const struct test *t, VkShaderModule vertex_module,
                            VkPipeline *pipeline)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex_module,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment,
          .pName = "main" }
    };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = t->samples
    };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS
    };
    VkPipelineColorBlendAttachmentState blend = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT };
    VkPipelineColorBlendStateCreateInfo blending = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend
    };
    VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT,
                                VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
                                VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = sizeof(states) / sizeof(states[0]),
        .pDynamicStates = states
    };
    VkFormat format = COLOR_FORMAT;
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .viewMask = t->clears ? VIEW_MASK : 0,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
        .depthAttachmentFormat = DEPTH_FORMAT
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = t->barrier ? NULL : &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth,
                                          .pColorBlendState = &blending,
                                          .pDynamicState = &dynamic,
                                          .layout = layout,
                                          .renderPass = t->barrier ? store_pass : VK_NULL_HANDLE };

    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

static bool create_target(VkFormat format, VkSampleCountFlagBits samples, uint32_t layers,
                          struct target *target)
{
    bool depth = format == DEPTH_FORMAT;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { WIDTH, HEIGHT, 1 },
                               .mipLevels = 1,
                               .arrayLayers = layers,
                               .samples = samples,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                              : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                                    VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                          : VK_IMAGE_VIEW_TYPE_2D,
                                   .format = format,
                                   .subresourceRange = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                               : VK_IMAGE_ASPECT_COLOR_BIT,
                                                         0, 1, 0, layers } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &target->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, target->image, &req);
    view.image = target->image;
    return allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) &&
           ok(vkBindImageMemory(device, target->image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view, NULL, &target->view), "vkCreateImageView");
}

static VkImageMemoryBarrier2 to_general(const struct target *target, VkImageAspectFlags aspect)
{
    return (VkImageMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                    .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                    .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT |
                                                     VK_ACCESS_2_MEMORY_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = target->image,
                                    .subresourceRange = { aspect, 0, 1, 0,
                                                          VK_REMAINING_ARRAY_LAYERS } };
}

static VkRect2D pixel_rect(uint32_t pixel)
{
    return (VkRect2D){ { (int32_t)(pixel % WIDTH), (int32_t)(pixel / WIDTH) }, { 1, 1 } };
}

/* Draws <rect> with all viewports and scissors of the case set again. The
 * vertices only use the first ones. */
static void draw(const struct test *t, VkRect2D rect, float depth, float number)
{
    VkRect2D scissors[MAX_VIEWPORTS] = { rect };
    struct draw push = { depth, number };

    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                       sizeof(push), &push);
    vkCmdSetScissorWithCount(cmd, t->viewports, scissors);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

/* Has the vertex shader store <value> to all values. */
static void store(VkPipeline pipeline, uint32_t value, uint32_t turns)
{
    struct store push = { value_address, value, turns };

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, store_pipeline);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                       sizeof(struct draw), sizeof(push), &push);
    vkCmdDraw(cmd, STORES, 1, 0, 0);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
}

/* The next stores of vertex shaders wait for those before. A barrier for a
 * read would end the encoder by itself. */
static void store_barrier(void)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                                .srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
                                .dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };

    vkCmdPipelineBarrier2(cmd, &info);
}

static void draw_all(const struct test *t, VkPipeline pipeline)
{
    VkRect2D all = { { 0, 0 }, { WIDTH, HEIGHT } };
    uint32_t i;

    for (i = 0; i < t->draws; i++)
    {
        if (t->barrier && i == STORE_DRAW)
        {
            store(pipeline, 1, STORE_TURNS);
            store_barrier();
        }
        if (t->barrier && i == STORE_DRAW + 1) store(pipeline, 2, 0);
        if (t->discard)
        {
            vkCmdSetRasterizerDiscardEnable(cmd, VK_TRUE);
            draw(t, pixel_rect(i), 0.25f, DISCARDED);
            vkCmdSetRasterizerDiscardEnable(cmd, VK_FALSE);
        }
        draw(t, pixel_rect(i), 0.5f, (float)(i + 1));
    }
    draw(t, all, 0.75f, BEHIND);
}

/* A draw for the viewports, then the clears. */
static void clear_all(const struct test *t)
{
    VkConditionalRenderingBeginInfoEXT predicate = {
        .sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT, .buffer = value_buffer
    };
    uint32_t i;

    draw(t, pixel_rect(PIXELS - 1), 0.5f, BEHIND);
    if (t->predicate) vkCmdBeginConditionalRenderingEXT(cmd, &predicate);
    for (i = 0; i < t->draws; i++)
    {
        VkClearAttachment clear = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
        VkClearRect rect = { pixel_rect(i), 0, 1 };

        clear.clearValue.color.float32[0] = (float)(i + 1);
        vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
    }
    if (t->predicate) vkCmdEndConditionalRenderingEXT(cmd);
}

static bool begin_store_pass(const struct target *color, const struct target *depth)
{
    VkImageView views[2] = { color->view, depth->view };
    VkFramebufferCreateInfo framebuffer = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                            .renderPass = store_pass,
                                            .attachmentCount = 2,
                                            .pAttachments = views,
                                            .width = WIDTH,
                                            .height = HEIGHT,
                                            .layers = 1 };
    VkClearValue clears[2] = { { .color.float32 = { CLEARED } }, { .depthStencil.depth = 1.0f } };
    VkRenderPassBeginInfo info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                   .renderPass = store_pass,
                                   .renderArea = { .extent = { WIDTH, HEIGHT } },
                                   .clearValueCount = 2,
                                   .pClearValues = clears };

    if (!ok(vkCreateFramebuffer(device, &framebuffer, NULL, &info.framebuffer),
            "vkCreateFramebuffer"))
        return false;
    vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
    return true;
}

static bool record_pass(const struct test *t, VkPipeline pipeline, const struct target *color,
                        const struct target *resolve, const struct target *depth)
{
    bool resolves = t->samples != VK_SAMPLE_COUNT_1_BIT;
    VkRenderingAttachmentInfo color_info = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = color->view,
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .resolveMode = resolves ? VK_RESOLVE_MODE_AVERAGE_BIT : VK_RESOLVE_MODE_NONE,
        .resolveImageView = resolve->view,
        .resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = resolves ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.color.float32 = { CLEARED }
    };
    VkRenderingAttachmentInfo depth_info = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = depth->view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                             .clearValue.depthStencil.depth = 1.0f };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = { .extent = { WIDTH, HEIGHT } },
                             .layerCount = 1,
                             .viewMask = t->clears ? VIEW_MASK : 0,
                             .colorAttachmentCount = 1,
                             .pColorAttachments = &color_info,
                             .pDepthAttachment = &depth_info };
    VkViewport viewports[MAX_VIEWPORTS];
    uint32_t i;

    for (i = 0; i < t->viewports; i++)
        viewports[i] = (VkViewport){ 0, 0, WIDTH, HEIGHT, 0, 1 };
    if (!t->barrier)
        vkCmdBeginRendering(cmd, &info);
    else if (!begin_store_pass(color, depth))
        return false;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewportWithCount(cmd, t->viewports, viewports);
    vkCmdSetRasterizerDiscardEnable(cmd, VK_FALSE);
    if (t->clears)
        clear_all(t);
    else
    {
        vkCmdBeginQuery(cmd, occlusion, 0, VK_QUERY_CONTROL_PRECISE_BIT);
        draw_all(t, pipeline);
        vkCmdEndQuery(cmd, occlusion, 0);
    }
    if (t->barrier)
        vkCmdEndRenderPass(cmd);
    else
        vkCmdEndRendering(cmd);
    return true;
}

static void record_readback(VkImage image, uint32_t layers)
{
    VkMemoryBarrier2 memory = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT
    };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, layers },
                               .imageExtent = { WIDTH, HEIGHT, 1 } };

    vkCmdPipelineBarrier2(cmd, &info);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, pixel_buffer, 1, &copy);
    vkCmdPipelineBarrier2(cmd, &info);
}

/* The color of <pixel> after the pass. */
static float want_color(const struct test *t, uint32_t pixel)
{
    if (pixel < t->draws) return (float)(pixel + 1);
    if (t->clears && pixel != PIXELS - 1) return CLEARED;
    return BEHIND;
}

static uint32_t wrong_pixels(const struct test *t, uint32_t layers)
{
    uint32_t wrong = 0, layer, i;

    for (layer = 0; layer < layers; layer++)
    {
        if (t->clears && !(VIEW_MASK & (1u << layer))) continue;
        for (i = 0; i < PIXELS; i++)
        {
            float got = pixel_map[layer * PIXELS + i];

            if (got == want_color(t, i)) continue;
            if (!wrong++)
                printf("vkpassscissors: %s: pixel %u of layer %u is %g, not %g\n", t->name, i, layer,
                       got, want_color(t, i));
        }
    }
    return wrong;
}

/* The values that are not those of the second store. */
static uint32_t wrong_values(const struct test *t)
{
    uint32_t wrong = 0, i;

    for (i = 0; t->barrier && i < STORES; i++)
        if (value_map[i] != 2 && !wrong++)
            printf("vkpassscissors: %s: value %u is %u, not 2\n", t->name, i, value_map[i]);
    return wrong;
}

/* Returns whether the case went wrong, or -1 when it could not run. */
static int run_case(const struct test *t)
{
    uint32_t layers = t->clears ? MAX_LAYERS : 1, wrong, values, encoders;
    bool resolves = t->samples != VK_SAMPLE_COUNT_1_BIT;
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
    uint64_t samples = 0, want_samples = (uint64_t)PIXELS * t->samples;
    struct target color, depth, resolve = { 0 };
    VkImageMemoryBarrier2 barriers[3];
    VkPipeline pipeline;

    if (!create_pipeline(t, vertex, &pipeline) ||
        (t->barrier && !create_pipeline(t, store_vertex, &store_pipeline)) ||
        !create_target(COLOR_FORMAT, t->samples, layers, &color) ||
        !create_target(DEPTH_FORMAT, t->samples, layers, &depth) ||
        (resolves && !create_target(COLOR_FORMAT, VK_SAMPLE_COUNT_1_BIT, layers, &resolve)))
        return -1;
    barriers[0] = to_general(&color, VK_IMAGE_ASPECT_COLOR_BIT);
    barriers[1] = to_general(&depth, VK_IMAGE_ASPECT_DEPTH_BIT);
    barriers[2] = to_general(&resolve, VK_IMAGE_ASPECT_COLOR_BIT);
    info.imageMemoryBarrierCount = resolves ? 3 : 2;
    info.pImageMemoryBarriers = barriers;
    memset(value_map, 0, STORES * sizeof(*value_map));
    value_map[0] = t->predicate;

    if (!ok(vkResetCommandPool(device, command_pool, 0), "vkResetCommandPool") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return -1;
    vkCmdPipelineBarrier2(cmd, &info);
    vkCmdResetQueryPool(cmd, occlusion, 0, 1);
    encoders = encoder_count;
    if (!record_pass(t, pipeline, &color, &resolve, &depth)) return -1;
    encoders = encoder_count - encoders;
    record_readback(resolves ? resolve.image : color.image, layers);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences"))
        return -1;
    if (t->clears)
        samples = want_samples;
    else if (!ok(vkGetQueryPoolResults(device, occlusion, 0, 1, sizeof(samples), &samples,
                                       sizeof(samples), VK_QUERY_RESULT_64_BIT),
                 "vkGetQueryPoolResults"))
        return -1;

    wrong = wrong_pixels(t, layers);
    if (wrong) printf("vkpassscissors: %s: %u pixels wrong\n", t->name, wrong);
    values = wrong_values(t);
    if (values) printf("vkpassscissors: %s: %u values wrong\n", t->name, values);
    if (samples != want_samples)
        printf("vkpassscissors: %s: the query has %llu samples, not %llu\n", t->name, samples,
               want_samples);
    if (encoders != t->encoders)
        printf("vkpassscissors: %s: %u render encoders, not %u\n", t->name, encoders, t->encoders);
    if (wrong || values || samples != want_samples || encoders != t->encoders) return 1;
    printf("vkpassscissors: %s: ok\n", t->name);
    return 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkpassscissors",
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
        printf("vkpassscissors: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkpassscissors: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkpassscissors: the loader has no %s\n", #name);                                   \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !count_encoders() || !create_objects()) return 2;

    for (i = 0; i < CASES; i++)
    {
        int wrong = run_case(&cases[i]);

        if (wrong < 0) return 2;
        failed += wrong;
    }
    if (failed)
        printf("vkpassscissors: FAIL, %d cases failed\n", failed);
    else
        printf("vkpassscissors: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
