/*
 * vkdepthbias <libvulkan.1.dylib>: check the depth bias vkd3d-proton asks for
 * on a D24 target. Apple GPUs have no D24, so the target is
 * D32_SFLOAT_S8_UINT, and the constant factor counts in units of a UNORM format
 * through VK_EXT_depth_bias_control. D3D11.3 15.10 has the values: the bias is
 * the constant factor times 1 / (2^24 - 1) plus the slope factor times the
 * slope, limited by the clamp, and the sum of it and the depth is clamped to
 * the depth range of the viewport (17.10). Points and lines get no bias. On a
 * device without the extension the program draws with vkCmdSetDepthBias, as
 * vkd3d-proton does there, and the unit follows the depth of the primitive.
 *
 * Each case below is a draw into a target of its own, of which the program
 * reads one pixel. The cases have depth clip on or off, depths from 0 to 1, a
 * bias of either sign with a clamp and a slope, reversed and narrow depth
 * ranges, a w far from 1, a fragment shader that writes depth, and points and
 * lines from the application, a tessellator and a geometry shader. "float unit"
 * has the bias of a D32 target, which has to stay as Metal has it.
 *
 * Prints a line per wrong case and a count. Exits with 2 when it could not run,
 * a missing feature and a failed setup, submit or wait included, else with 1
 * when a case was wrong, 0 otherwise. A watchdog ends a run that hangs with 2
 * after a few seconds. Build it against the Vulkan headers (-I) the loader was
 * built with.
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

#include "vkdepthbias.vert.h"
#include "vkdepthbias.frag.h"
#include "vkdepthbias.tesc.h"
#include "vkdepthbias.tese.h"
#include "vkdepthbias-lines.tese.h"
#include "vkdepthbias.geom.h"
#include "vkdepthbias-lines.geom.h"

#define SIDE 8
#define PIXEL 4        /* x and y of the pixel a case reads, its center is at 0.125 */
#define CLEAR 0.0625f  /* the depth where nothing is drawn, which no case expects otherwise */
#define WRITTEN 0.375f /* the depth vkdepthbias.frag writes */
#define UNIT (1.0f / 16777215)
#define FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkEnumerateDeviceExtensionProperties)                                                        \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceProcAddr)                                                                         \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkBindBufferMemory)                                                                          \
    X(vkBindImageMemory)                                                                           \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetDepthBias)                                                                           \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE
static PFN_vkCmdSetDepthBias2EXT set_depth_bias2; /* NULL without the extension */

/* What the rasterizer gets, and the fragment shader. */
enum kind
{
    TRIANGLES,
    WRITES_DEPTH,
    TESSELLATED,
    GEOMETRY,
    POINTS,
    LINES,
    TESSELLATED_LINES,
    GEOMETRY_LINES,
    KINDS
};

static const char *const kind_names[KINDS] = {
    "triangle", "written depth", "tessellated triangle", "geometry shader's triangle",
    "point",    "line",          "tessellator's line",   "geometry shader's line",
};

static bool is_triangle(enum kind kind)
{
    return kind <= GEOMETRY;
}

struct bias
{
    float constant, slope, clamp;
};

struct bias_case
{
    enum kind kind;
    float z, slope, w, low, high;
    struct bias bias;
    bool clip;
    bool unclamped;  /* depth clamp is off too, so the depth range limits nothing */
    bool dynamic;    /* the pipeline leaves the bias to the command buffer */
    bool float_unit; /* the bias of a D32 target */
    bool second;     /* drawn to the second of two viewports, the first has the range 0 to 0.5 */
    bool past;       /* with a viewport index past the 16 there can be */
};

/* The bias a pipeline with a static one has, in units of the target. */
static const struct bias static_bias = { 1000.0f, 0.0f, 0.0f };

#define MAX_CASES 160
static struct bias_case cases[MAX_CASES];
static uint32_t case_count;

struct push
{
    float z, slope, w;
    int32_t viewport, triangle;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkBuffer buffer;
static float *output;
static VkImage image;
static VkImageView view;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipelines[KINDS][3][3];

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkdepthbias: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkdepthbias: no result within the watchdog's limit\n";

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

static struct bias_case *add_case(enum kind kind, float z, struct bias bias, bool clip)
{
    struct bias_case *c = &cases[case_count++];

    *c = (struct bias_case){ .kind = kind, .z = z, .w = 1.0f, .high = 1.0f, .bias = bias,
                             .clip = clip, .dynamic = true };
    return c;
}

/* The cases of one depth clip mode. */
static void add_cases(bool clip)
{
    static const float depths[] = { 0.0f, 1.0f / 64, 0.1f, 0.25f, 0.5f, 0.75f, 1.0f };
    static const float constants[] = { 1.0f, 1000.0f, -1000.0f };
    static const float rest = 500 * UNIT;
    struct bias_case *c;
    uint32_t i, j;

    for (i = 0; i < sizeof(depths) / sizeof(depths[0]); i++)
    {
        for (j = 0; j < sizeof(constants) / sizeof(constants[0]); j++)
            add_case(TRIANGLES, depths[i], (struct bias){ constants[j] }, clip);
        add_case(TRIANGLES, depths[i], static_bias, clip)->dynamic = false;
        c = add_case(TRIANGLES, depths[i], static_bias, clip);
        c->float_unit = true;
        c->dynamic = i % 2;
    }
    /* the clamp limits the constant alone, and its sum with the slope */
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f, 0.0f, rest }, clip);
    add_case(TRIANGLES, 0.1f, (struct bias){ -1000.0f, 0.0f, -rest }, clip);
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f, 0.0f, -rest }, clip);
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f, 2.0f }, clip)->slope = 0.05f;
    add_case(TRIANGLES, 0.1f, (struct bias){ -1000.0f, 2.0f }, clip)->slope = 0.05f;
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f, 2.0f, 0.001f }, clip)->slope = 0.05f;
    add_case(TRIANGLES, 0.1f, (struct bias){ -1000.0f, -2.0f, -0.001f }, clip)->slope = 0.05f;
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f, 2.0f, rest }, clip)->slope = 0.05f;
    /* depth ranges, w, a second viewport */
    c = add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f }, clip);
    c->low = 1.0f, c->high = 0.0f;
    c = add_case(TRIANGLES, 0.5f, (struct bias){ -1000.0f }, clip);
    c->low = 0.1f, c->high = 0.3f;
    c = add_case(TRIANGLES, 0.5f, (struct bias){ 1000.0f }, clip);
    c->low = 0.1f, c->high = 0.3f, c->second = true;
    add_case(TRIANGLES, 0.1f, (struct bias){ 1000.0f }, clip)->w = 1000.0f;
    add_case(TRIANGLES, 0.75f, (struct bias){ 1000.0f }, clip)->w = 1.0f / 128;
    /* past the near and far plane: clipped where the application's range ends, or clamped */
    add_case(TRIANGLES, -100 * UNIT, (struct bias){ 1000.0f }, clip);
    add_case(TRIANGLES, 1 + 100 * UNIT, (struct bias){ -1000.0f }, clip);
    /* a written depth has no bias, and the clamp to the range does not move */
    add_case(WRITES_DEPTH, 0.5f, (struct bias){ 100000.0f }, clip);
    c = add_case(WRITES_DEPTH, 0.5f, (struct bias){ 100000.0f }, clip);
    c->high = 0.25f;
    c = add_case(WRITES_DEPTH, 0.5f, (struct bias){ -100000.0f }, clip);
    c->low = 0.5f;
    for (i = TESSELLATED; i < KINDS; i++) add_case(i, 0.1f, (struct bias){ 1000.0f }, clip);
}

static struct bias_case *add_unclamped(float z, float constant, float low, float high)
{
    struct bias_case *c = add_case(TRIANGLES, z, (struct bias){ constant }, false);

    c->unclamped = true;
    c->low = low, c->high = high;
    return c;
}

/* The cases with depth clip and depth clamp off, where the vertex stage applies the depth range.
 * Every depth, range and w is a sum of few powers of two, so the range costs no rounding. */
static void add_unclamped_cases(void)
{
    add_unclamped(0.125f, 1000.0f, 0.0f, 1.0f);
    add_unclamped(0.25f, 1000.0f, 1.0f, 0.0f);
    add_unclamped(0.5f, -1000.0f, 0.25f, 0.5f);
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.5f)->second = true;
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.5f)->w = 1024.0f;
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.5f)->w = 1.0f / 128;
    /* outside the range on either side, where the depth goes on */
    add_unclamped(1.5f, 1000.0f, 0.25f, 0.5f);
    add_unclamped(-0.25f, 1000.0f, 0.25f, 0.5f);
    /* an empty range */
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.25f);
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.25f)->w = 1.0f / 128;
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.5f)->float_unit = true;
    /* D3D takes viewport 0 (D3D11.3 15.8.1). Vulkan does not allow such an index. */
    add_unclamped(0.5f, 1000.0f, 0.25f, 0.5f)->past = true;
}

static bool has_extension(const char *name)
{
    static VkExtensionProperties extensions[512];
    uint32_t count = 512, i;

    if (vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions) < 0) return false;
    for (i = 0; i < count; i++)
        if (!strcmp(extensions[i].extensionName, name)) return true;
    return false;
}

static bool create_device(void)
{
    const char *extensions[2] = { VK_EXT_DEPTH_CLIP_ENABLE_EXTENSION_NAME,
                                  VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME };
    VkPhysicalDeviceDepthBiasControlFeaturesEXT bias_control = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_BIAS_CONTROL_FEATURES_EXT,
        .depthBiasControl = VK_TRUE,
        .leastRepresentableValueForceUnormRepresentation = VK_TRUE
    };
    VkPhysicalDeviceDepthClipEnableFeaturesEXT depth_clip = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_ENABLE_FEATURES_EXT,
        .depthClipEnable = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &depth_clip,
        .shaderOutputViewportIndex = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &features12,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .depthClamp = VK_TRUE, .depthBiasClamp = VK_TRUE,
                                          .geometryShader = VK_TRUE, .tessellationShader = VK_TRUE,
                                          .multiViewport = VK_TRUE };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = extensions,
                                .pEnabledFeatures = &features };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkdepthbias: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkdepthbias: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (has_extension(VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME))
    {
        info.enabledExtensionCount = 2;
        depth_clip.pNext = &bias_control;
    }
    else
        printf("vkdepthbias: no %s\n", VK_EXT_DEPTH_BIAS_CONTROL_EXTENSION_NAME);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (i == count)
    {
        printf("vkdepthbias: no queue family with graphics\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    if (depth_clip.pNext &&
        !(set_depth_bias2 = (PFN_vkCmdSetDepthBias2EXT)vkGetDeviceProcAddr(
              device, "vkCmdSetDepthBias2EXT")))
    {
        printf("vkdepthbias: no vkCmdSetDepthBias2EXT\n");
        return false;
    }
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags,
                     VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req->size };
    VkPhysicalDeviceMemoryProperties types;
    uint32_t i;

    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (i = 0; i < types.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) &&
            (types.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == types.memoryTypeCount)
    {
        printf("vkdepthbias: no memory type with %#x\n", flags);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, memory), "vkAllocateMemory");
}

/* The mapped buffer with a depth per case, filled with a value no depth has. */
static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(float) * MAX_CASES,
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&output), "vkMapMemory"))
        return false;
    memset(output, 0xff, info.size);
    return true;
}

static bool create_image(void)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIDE, SIDE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = FORMAT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT |
                                                                  VK_IMAGE_ASPECT_STENCIL_BIT,
                                                              0, 1, 0, 1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image, &req);
    view_info.image = image;
    return allocate(&req, 0, &memory) &&
           ok(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, &view), "vkCreateImageView");
}

static VkPipelineShaderStageCreateInfo stage(VkShaderStageFlagBits bit, const uint32_t *code,
                                             size_t size)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };
    VkPipelineShaderStageCreateInfo made = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = bit, .pName = "main"
    };

    ok(vkCreateShaderModule(device, &info, NULL, &made.module), "vkCreateShaderModule");
    return made;
}

static VkDepthBiasRepresentationInfoEXT representation(bool float_unit)
{
    return (VkDepthBiasRepresentationInfoEXT){
        .sType = VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT,
        .depthBiasRepresentation =
            float_unit ? VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORMAT_EXT
                       : VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT
    };
}

/* The pipeline of a case: its kind, depth clip and clamp, and a bias from the command buffer or
 * static_bias in either unit. */
static VkPipeline *pipeline_of(const struct bias_case *c)
{
    return &pipelines[c->kind][c->unclamped ? 2 : c->clip][c->dynamic ? 0 : 1 + c->float_unit];
}

static bool create_pipeline(const struct bias_case *c)
{
#define STAGE(bit, name) stages[count++] = stage(VK_SHADER_STAGE_##bit##_BIT, name, sizeof(name))
    static const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT,
                                             VK_DYNAMIC_STATE_DEPTH_BIAS };
    static const VkRect2D scissors[2] = { { { 0, 0 }, { SIDE, SIDE } },
                                          { { 0, 0 }, { SIDE, SIDE } } };
    VkPipelineShaderStageCreateInfo stages[4];
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineTessellationStateCreateInfo tessellation = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO, .patchControlPoints = 3
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 2,
        .scissorCount = 2,
        .pScissors = scissors
    };
    VkDepthBiasRepresentationInfoEXT bias_info = representation(c->float_unit);
    VkPipelineRasterizationDepthClipStateCreateInfoEXT clip = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_DEPTH_CLIP_STATE_CREATE_INFO_EXT,
        .pNext = set_depth_bias2 ? &bias_info : NULL,
        .depthClipEnable = c->clip
    };
    /* D3D clamps with depth clip on too */
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .pNext = &clip,
        .depthClampEnable = !c->unclamped,
        .depthBiasEnable = VK_TRUE,
        .depthBiasConstantFactor = static_bias.constant,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS
    };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = c->dynamic ? 2 : 1,
        .pDynamicStates = states
    };
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .depthAttachmentFormat = FORMAT,
                                                .stencilAttachmentFormat = FORMAT };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pTessellationState = &tessellation,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &samples,
                                          .pDepthStencilState = &depth,
                                          .pDynamicState = &dynamic,
                                          .layout = pipeline_layout };
    uint32_t count = 0;

    STAGE(VERTEX, vkdepthbias_vert);
    if (c->kind == WRITES_DEPTH) STAGE(FRAGMENT, vkdepthbias_frag);
    if (c->kind == TESSELLATED || c->kind == TESSELLATED_LINES)
    {
        STAGE(TESSELLATION_CONTROL, vkdepthbias_tesc);
        assembly.topology = VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
    }
    if (c->kind == TESSELLATED) STAGE(TESSELLATION_EVALUATION, vkdepthbias_tese);
    if (c->kind == TESSELLATED_LINES) STAGE(TESSELLATION_EVALUATION, vkdepthbias_lines_tese);
    if (c->kind == GEOMETRY) STAGE(GEOMETRY, vkdepthbias_geom);
    if (c->kind == GEOMETRY_LINES) STAGE(GEOMETRY, vkdepthbias_lines_geom);
    if (c->kind == POINTS) assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    if (c->kind == LINES) assembly.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    info.stageCount = count;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline_of(c)),
              "vkCreateGraphicsPipelines");
#undef STAGE
}

static bool create_pipelines(void)
{
    VkPushConstantRange range = { VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(struct push) };
    VkPipelineLayoutCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .pushConstantRangeCount = 1,
                                        .pPushConstantRanges = &range };
    uint32_t i;

    if (!ok(vkCreatePipelineLayout(device, &info, NULL, &pipeline_layout), "vkCreatePipelineLayout"))
        return false;
    for (i = 0; i < case_count; i++)
        if (!*pipeline_of(&cases[i]) && !create_pipeline(&cases[i])) return false;
    return true;
}

static void transition(VkCommandBuffer cmd, bool to_copy)
{
    static const VkAccessFlags write = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    static const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                                              VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = to_copy ? write : 0,
                                     .dstAccessMask = to_copy ? VK_ACCESS_TRANSFER_READ_BIT : write,
                                     .oldLayout = to_copy ? VK_IMAGE_LAYOUT_GENERAL
                                                          : VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT |
                                                               VK_IMAGE_ASPECT_STENCIL_BIT,
                                                           0, 1, 0, 1 } };

    vkCmdPipelineBarrier(cmd, to_copy ? tests : VK_PIPELINE_STAGE_TRANSFER_BIT,
                         to_copy ? VK_PIPELINE_STAGE_TRANSFER_BIT : tests, 0, 0, NULL, 0, NULL, 1,
                         &barrier);
}

static void set_bias(VkCommandBuffer cmd, const struct bias_case *c)
{
    VkDepthBiasRepresentationInfoEXT unit = representation(c->float_unit);
    VkDepthBiasInfoEXT info = { .sType = VK_STRUCTURE_TYPE_DEPTH_BIAS_INFO_EXT,
                                .pNext = &unit,
                                .depthBiasConstantFactor = c->bias.constant,
                                .depthBiasClamp = c->bias.clamp,
                                .depthBiasSlopeFactor = c->bias.slope };

    if (set_depth_bias2)
        set_depth_bias2(cmd, &info);
    else
        vkCmdSetDepthBias(cmd, c->bias.constant, c->bias.clamp, c->bias.slope);
}

static void draw_case(VkCommandBuffer cmd, uint32_t i)
{
    const struct bias_case *c = &cases[i];
    VkRenderingAttachmentInfo depth = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                        .clearValue.depthStencil = { CLEAR, 0 } };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                                  .layerCount = 1,
                                  .pDepthAttachment = &depth,
                                  .pStencilAttachment = &depth };
    VkViewport viewports[2] = {
        { 0, 0, SIDE, SIDE, c->second ? 0.0f : c->low, c->second ? 0.5f : c->high },
        { 0, 0, SIDE, SIDE, c->low, c->high },
    };
    struct push push = { c->z, c->slope, c->w, c->past ? 16 : c->second,
                         c->kind != POINTS && c->kind != LINES };
    VkBufferImageCopy copy = { .bufferOffset = sizeof(float) * i,
                               .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                               .imageOffset = { PIXEL, PIXEL, 0 },
                               .imageExtent = { 1, 1, 1 } };

    transition(cmd, false);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, *pipeline_of(c));
    if (c->dynamic) set_bias(cmd, c);
    vkCmdSetViewport(cmd, 0, 2, viewports);
    vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, c->kind == POINTS ? 1 : c->kind == LINES ? 2 : 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    transition(cmd, true);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
}

static bool draw(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkCommandBuffer cmd;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkFence fence;
    uint32_t i;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    for (i = 0; i < case_count; i++) draw_case(cmd, i);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &barrier, 0, NULL, 0, NULL);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
}

static float limit(float value, float a, float b)
{
    return fminf(fmaxf(value, fminf(a, b)), fmaxf(a, b));
}

/* The depth a case has to store. */
static float expected(const struct bias_case *c)
{
    float range = c->high - c->low;
    float z = (c->z + c->slope * 0.125f) * range + c->low;
    float slope = fabsf(c->slope * range) * 2 / SIDE;
    float unit = c->float_unit ? z ? ldexpf(1.0f, ilogbf(z) - 23) : 0.0f : UNIT;
    float bias = c->bias.constant * unit + c->bias.slope * slope;

    if (c->clip && (c->z < 0 || c->z > 1)) return CLEAR;
    if (c->kind == WRITES_DEPTH) return limit(WRITTEN, c->low, c->high);
    if (!is_triangle(c->kind)) return z;
    if (c->bias.clamp > 0) bias = fminf(bias, c->bias.clamp);
    if (c->bias.clamp < 0) bias = fmaxf(bias, c->bias.clamp);
    return c->unclamped ? limit(z + bias, 0.0f, 1.0f) : limit(z + bias, c->low, c->high);
}

/* How far the depth of a case may be off. */
static float tolerance(const struct bias_case *c)
{
    if (c->float_unit) return 0;
    /* the interpolation of a sloped depth and Metal's slope: a few roundings of depths below 0.25,
     * each by a quarter of a unit at most */
    if (c->slope) return 2 * UNIT;
    /* one rounding of the sum, half a unit for a depth in [0.5, 1). A w of 1000 adds those of the
     * products and of the GPU's division, each a tenth of a unit at a depth of 0.1. At 0.75 the
     * division alone can cost a unit, with and without a bias, so the small w is a power of two. A
     * bias of 1 has to show. */
    return 0.5f * UNIT;
}

static bool check(uint32_t i)
{
    const struct bias_case *c = &cases[i];
    float want = expected(c), got = output[i];

    if (fabsf(got - want) <= tolerance(c)) return true;
    printf("vkdepthbias: %s, clip %s%s, %s%s bias (%g, %g, %g), z %g, slope %g, w %g, range %g to %g%s%s: "
           "%.9g, expected %.9g, %.2f units off\n",
           kind_names[c->kind], c->clip ? "on" : "off", c->unclamped ? ", clamp off" : "",
           c->dynamic ? "dynamic" : "static",
           c->float_unit ? ", float unit" : "", c->bias.constant, c->bias.slope, c->bias.clamp, c->z,
           c->slope, c->w, c->low, c->high, c->second ? ", second viewport" : "",
           c->past ? ", viewport index 16" : "", got, want,
           (got - want) / UNIT);
    return false;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkdepthbias",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    uint32_t i, wrong = 0;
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
        printf("vkdepthbias: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkdepthbias: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkdepthbias: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    add_cases(true);
    add_cases(false);
    add_unclamped_cases();
    if (!create_device() || !create_buffer() || !create_image() || !create_pipelines() || !draw())
        return 2;
    for (i = 0; i < case_count; i++) wrong += !check(i);
    printf("vkdepthbias: %u of %u cases wrong\n", wrong, case_count);
    return wrong ? 1 : 0;
}
