/*
 * vkpassorder <libvulkan.1.dylib>: check that render passes in a row that draw
 * to the same memory keep each other's colors without a barrier, for a program
 * with the engine name of vkd3d-proton. D3D12 orders such passes, Vulkan does
 * not, and vkd3d-proton has a barrier between them only when the image layout
 * changes, so KosmicKrisp orders the passes of this engine itself. It does so
 * only for passes that share a target, and the cases are the ways to share one.
 *
 * Every case but the resolve ones records PASSES passes. Each one loads all of
 * its targets, clears a texel of its own and stores them, so a pass that
 * overlaps with another one loses that one's texel. A slow draw on the texel,
 * which keeps its color, has the pass still run when the next one starts, also
 * when that one started late for a barrier on this one. The cases:
 *
 *   one-list    all passes in one command buffer
 *   lists       a command buffer a pass, all in one submission
 *   submits     a command buffer and a submission a pass
 *   secondary   the passes in secondary command buffers
 *   suspend     each pass suspended at the end of a command buffer and resumed
 *               in the next, ahead of the pass after it
 *   two-sets    the passes take turns on two sets of targets
 *   views       each four passes share targets, by views of other formats
 *   layers      so by the last of four layers of a mip level, the last three,
 *               the last two and the last one
 *   depth       so by depth and stencil once and then the depth alone
 *   alias       so by four images in the same memory
 *   sparse      so by four sparse images bound to the same memory
 *   fill        a vkCmdFillBuffer of another buffer between the passes
 *   split       a timestamp inside each pass, which has KosmicKrisp end the
 *               render encoder, a barrier and another timestamp
 *   many        behind passes on so many other targets that KosmicKrisp starts
 *               a new list of them
 *   apart       each pass on targets of its own, which needs no order
 *   resolve     for each layer of the targets, a multisampled pass that
 *               resolves to it and one that loads it and clears a texel
 *   resolve-depth  multisampled depth passes on one image, each resolved to a
 *               layer of its own by a draw that KosmicKrisp adds, which reads
 *               the image the next pass clears
 *
 * Not every case loses colors when the order is missing. On an M5 Max two-sets,
 * views, layers, depth, alias and sparse do so in some runs only, suspend in
 * hardly any and resolve-depth in none, since every pass of these two has a
 * barrier for its own first part or for the attachments it reads. So the program
 * also counts the barriers that Metal gets while the passes are recorded, and
 * each case has a bound: at least one for each pass that has to wait, and hardly
 * any in apart.
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case lost a color or is out of its bound, 0 otherwise. Build it with
 * -lobjc against the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <objc/runtime.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vkpassorder.frag.h"
#include "vkslowfs.frag.h"
#include "vkslowfs.vert.h"

#define SIZE 32
#define TEXELS (SIZE * SIZE)
#define PASSES 128
/* The passes that share targets where not all or none of them do. */
#define GROUP 4
#define GROUPS (PASSES / GROUP)
/* Of an image. */
#define MAX_LAYERS (GROUPS * GROUP)
#define TARGETS 8
#define FORMAT VK_FORMAT_R32_SFLOAT
#define DEPTH_FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
#define RESOLVE_LAYERS 64
/* Of the depth resolves, whose own draw is slow for its size. */
#define DEPTH_RESOLVE_LAYERS 16
#define DEPTH_RESOLVE_SIZE 1024
#define SECONDARIES 16
/* Of the slow draw. */
#define ITERATIONS 12000u
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

/* Of Metal's MTLStages. */
#define MTL_STAGE_FRAGMENT 2ul

#define ALL VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
#define ANY (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkGetPhysicalDeviceFeatures)                                                                 \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateQueryPool)                                                                           \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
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
    X(vkQueueBindSparse)                                                                           \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdExecuteCommands)                                                                        \
    X(vkCmdFillBuffer)                                                                             \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdWriteTimestamp2)                                                                        \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdClearDepthStencilImage)                                                                 \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier2)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* How the passes are spread over command buffers. */
enum split
{
    ONE_LIST,
    LISTS,
    SUBMITS,
    SECONDARY,
    SUSPEND,
};

/* How the passes reach their targets. Past the first two, only the passes of a
 * group share targets, so a driver that does not see it has no barrier between
 * any of the passes. */
enum reach
{
    SAME_VIEWS,
    OTHER_IMAGES,
    OTHER_FORMATS,
    FEWER_LAYERS,
    ONLY_DEPTH,
    ALIASED_IMAGES,
    SPARSE_IMAGES,
    /* A layer for each pass, so none shares any. */
    OWN_LAYERS,
};

/* What is recorded with each pass. */
enum work
{
    NO_WORK,
    FILL_BETWEEN,
    SPLIT_INSIDE,
    /* Passes on targets of their own ahead of the first one. */
    MANY_BEFORE,
};

/* How many barriers Metal gets while the passes are recorded. */
struct bounds
{
    uint32_t min, max;
};

#define AT_LEAST(count) { (count), UINT32_MAX }
#define AT_MOST(count) { 0, (count) }
/* Each pass of a group but the first waits for the one before. */
#define ONE_PER_SHARING_PASS AT_LEAST(PASSES - GROUPS)
/* Each pass has a barrier inside it, and all but the first wait for another. */
#define BOTH_IN_AND_BETWEEN AT_LEAST(2 * PASSES - 1)

static const struct test
{
    const char *name;
    enum split split;
    enum reach reach;
    enum work work;
    struct bounds barriers;
} cases[] = {
    { "one-list", ONE_LIST, SAME_VIEWS, NO_WORK, AT_LEAST(PASSES - 1) },
    { "lists", LISTS, SAME_VIEWS, NO_WORK, AT_LEAST(PASSES - 1) },
    { "submits", SUBMITS, SAME_VIEWS, NO_WORK, AT_LEAST(PASSES - 1) },
    { "secondary", SECONDARY, SAME_VIEWS, NO_WORK, AT_LEAST(PASSES - 1) },
    { "suspend", SUSPEND, SAME_VIEWS, NO_WORK, AT_LEAST(PASSES - 1) },
    { "two-sets", ONE_LIST, OTHER_IMAGES, NO_WORK, AT_LEAST(PASSES / 2 - 1) },
    { "views", ONE_LIST, OTHER_FORMATS, NO_WORK, ONE_PER_SHARING_PASS },
    { "layers", ONE_LIST, FEWER_LAYERS, NO_WORK, ONE_PER_SHARING_PASS },
    { "depth", ONE_LIST, ONLY_DEPTH, NO_WORK, ONE_PER_SHARING_PASS },
    { "alias", ONE_LIST, ALIASED_IMAGES, NO_WORK, ONE_PER_SHARING_PASS },
    { "sparse", ONE_LIST, SPARSE_IMAGES, NO_WORK, ONE_PER_SHARING_PASS },
    { "fill", ONE_LIST, SAME_VIEWS, FILL_BETWEEN, AT_LEAST(PASSES - 1) },
    { "split", ONE_LIST, SAME_VIEWS, SPLIT_INSIDE, BOTH_IN_AND_BETWEEN },
    { "many", ONE_LIST, SAME_VIEWS, MANY_BEFORE, AT_LEAST(PASSES - 1) },
    { "apart", ONE_LIST, OWN_LAYERS, NO_WORK, AT_MOST(PASSES / 8) },
};

#define CASES (sizeof(cases) / sizeof(cases[0]))

/* A command buffer a pass, one ahead of the passes and two behind them. */
#define MAX_COMMANDS (PASSES + 3)

/* What each fourth pass draws to, which can be the same images as those of
 * another set. */
struct set
{
    VkImage images[TARGETS];
    /* By group, only the first when all passes share the targets. */
    VkImageView views[GROUPS][TARGETS];
    VkFormat format;
    /* Of a view. */
    uint32_t layers;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkCommandBuffer commands[MAX_COMMANDS];
static VkCommandBuffer secondaries[SECONDARIES];
static VkFence fence;
static VkQueryPool timestamps;
static VkPipelineLayout slow_layout;
/* What the slow draws take: vkslowfs.frag only reads the iterations. */
struct slow
{
    uint32_t iterations;
    float depth;
    float zero;
};
/* The slow draw on color targets, on multisampled ones, and on depth with and
 * without stencil. */
static VkPipeline slow_color, slow_color_ms, slow_depth_stencil, slow_depth;
/* The targets, read back one behind the other. */
static VkBuffer texel_buffer;
static float *texel_map;
/* What the fill case fills. */
static VkBuffer other_buffer;

/* The command buffers the case has begun so far. */
static uint32_t command_count;
/* From the fragment work of earlier encoders to that of later ones, so far. */
static uint32_t barrier_count;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkpassorder: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkpassorder: no result within the watchdog's limit\n";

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
        printf("vkpassorder: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    static const char *const extensions[] = { VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    /* For the barrier inside a pass of the split case. */
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR local_read = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR,
        .dynamicRenderingLocalRead = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &local_read,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .sparseBinding = VK_TRUE,
                                          .sparseResidencyImage2D = VK_TRUE,
                                          .sparseResidencyAliased = VK_TRUE };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = extensions,
                                .pEnabledFeatures = &features };
    VkPhysicalDeviceFeatures have;
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkpassorder: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkpassorder: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures(physical, &have);
    if (!have.sparseBinding || !have.sparseResidencyImage2D || !have.sparseResidencyAliased)
    {
        printf("vkpassorder: the device has no aliased sparse images\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkpassorder: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* What Metal's method takes: the stages after, the stages before, options. */
typedef void (*barrier_fn)(id, SEL, unsigned long, unsigned long, unsigned long);

static void count_calls(Method method)
{
    SEL name = method_getName(method);
    barrier_fn original = (barrier_fn)method_getImplementation(method);
    void (^counted)(id, unsigned long, unsigned long, unsigned long) =
        ^(id self, unsigned long after, unsigned long before, unsigned long options) {
          /* Metal's validation layer calls the method of the encoder it wraps. */
          static bool inside;
          bool outer = !inside;

          inside = true;
          if (outer && (after & before & MTL_STAGE_FRAGMENT)) barrier_count++;
          original(self, name, after, before, options);
          if (outer) inside = false;
        };

    method_setImplementation(method, imp_implementationWithBlock((id)counted));
}

/* Counts the barriers KosmicKrisp asks Metal for from here on, whatever classes
 * its encoders have. */
static bool count_barriers(void)
{
    SEL name = sel_registerName("barrierAfterQueueStages:beforeStages:visibilityOptions:");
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
    if (!found) printf("vkpassorder: no Metal class has %s\n", sel_getName(name));
    return found;
}

static bool create_commands(void)
{
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = MAX_COMMANDS };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo queries = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                      .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                      .queryCount = 2 * PASSES };

    if (!ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    info.commandPool = command_pool;
    if (!ok(vkAllocateCommandBuffers(device, &info, commands), "vkAllocateCommandBuffers"))
        return false;
    info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    info.commandBufferCount = SECONDARIES;
    return ok(vkAllocateCommandBuffers(device, &info, secondaries), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreateQueryPool(device, &queries, NULL, &timestamps), "vkCreateQueryPool");
}

static bool create_buffer(VkDeviceSize size, VkBuffer *buffer, float **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(req,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)map), "vkMapMemory");
}

/* Creates an image in <memory>, or in memory of its own, which it returns. */
static bool create_image(const VkImageCreateInfo *info, VkDeviceMemory *memory, VkImage *image)
{
    VkMemoryRequirements req;

    if (!ok(vkCreateImage(device, info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    if (!*memory && !allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memory)) return false;
    if (info->flags & VK_IMAGE_CREATE_SPARSE_BINDING_BIT)
    {
        VkSparseImageMemoryBind binds[MAX_LAYERS];
        VkSparseImageMemoryBindInfo image_binds = { *image, info->arrayLayers, binds };
        VkBindSparseInfo sparse = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                                    .imageBindCount = 1,
                                    .pImageBinds = &image_binds };
        uint32_t i;

        for (i = 0; i < info->arrayLayers; i++)
            binds[i] = (VkSparseImageMemoryBind){ .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, i },
                                                  .extent = info->extent,
                                                  .memory = *memory,
                                                  .memoryOffset =
                                                      i * (req.size / info->arrayLayers) };
        return ok(vkQueueBindSparse(queue, 1, &sparse, VK_NULL_HANDLE), "vkQueueBindSparse");
    }
    return ok(vkBindImageMemory(device, *image, *memory, 0), "vkBindImageMemory");
}

static bool create_view(VkImage image, VkFormat format, uint32_t level, uint32_t layer,
                        uint32_t layers, VkImageView *view)
{
    VkImageAspectFlags aspects = format == DEPTH_FORMAT
                                     ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                     : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageViewCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = image,
                                   .viewType = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                                                          : VK_IMAGE_VIEW_TYPE_2D,
                                   .format = format,
                                   .subresourceRange = { aspects, level, 1, layer, layers } };

    return ok(vkCreateImageView(device, &info, NULL, view), "vkCreateImageView");
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool create_slow_pipeline(VkShaderModule vertex, VkShaderModule fragment,
                                 VkSampleCountFlagBits samples, VkFormat depth, VkFormat stencil,
                                 VkPipeline *pipeline)
{
    uint32_t colors = depth ? 0 : TARGETS;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex,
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
    VkViewport area = { 0, 0, SIZE, SIZE, 0, 1 };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &area,
        .scissorCount = 1
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = samples
    };
    VkPipelineDepthStencilStateCreateInfo depth_test = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthWriteEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_ALWAYS
    };
    /* The first target keeps its color plus 0 times the shader's, so the shader
     * has to run. It has no output for the others. */
    VkPipelineColorBlendAttachmentState blend[TARGETS] = {
        { .blendEnable = VK_TRUE,
          .srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR,
          .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
          .srcAlphaBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA,
          .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
          .colorWriteMask = VK_COLOR_COMPONENT_R_BIT }
    };
    VkPipelineColorBlendStateCreateInfo blending = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = colors,
        .pAttachments = blend
    };
    VkDynamicState scissor = VK_DYNAMIC_STATE_SCISSOR;
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 1,
        .pDynamicStates = &scissor
    };
    VkFormat formats[TARGETS];
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = colors,
        .pColorAttachmentFormats = formats,
        .depthAttachmentFormat = depth,
        .stencilAttachmentFormat = stencil
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pDepthStencilState = &depth_test,
                                          .pColorBlendState = &blending,
                                          .pDynamicState = &dynamic,
                                          .layout = slow_layout };
    uint32_t i;

    for (i = 0; i < TARGETS; i++)
        formats[i] = FORMAT;
    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

static bool create_pipelines(void)
{
    VkPushConstantRange range = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct slow) };
    VkPipelineLayoutCreateInfo info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                        .pushConstantRangeCount = 1,
                                        .pPushConstantRanges = &range };
    const VkFormat none = VK_FORMAT_UNDEFINED;
    VkShaderModule vert, color, depth;

    return create_module(vkslowfs_vert, sizeof(vkslowfs_vert), &vert) &&
           create_module(vkslowfs_frag, sizeof(vkslowfs_frag), &color) &&
           create_module(vkpassorder_frag, sizeof(vkpassorder_frag), &depth) &&
           ok(vkCreatePipelineLayout(device, &info, NULL, &slow_layout),
              "vkCreatePipelineLayout") &&
           create_slow_pipeline(vert, color, VK_SAMPLE_COUNT_1_BIT, none, none, &slow_color) &&
           create_slow_pipeline(vert, color, VK_SAMPLE_COUNT_4_BIT, none, none, &slow_color_ms) &&
           create_slow_pipeline(vert, depth, VK_SAMPLE_COUNT_1_BIT, DEPTH_FORMAT, DEPTH_FORMAT,
                                &slow_depth_stencil) &&
           create_slow_pipeline(vert, depth, VK_SAMPLE_COUNT_1_BIT, DEPTH_FORMAT, none,
                                &slow_depth);
}

static uint32_t target_count(enum reach reach) { return reach == ONLY_DEPTH ? 1 : TARGETS; }

/* The mip level the passes draw to. */
static uint32_t target_level(enum reach reach) { return reach == FEWER_LAYERS ? 1 : 0; }

static bool in_groups(enum reach reach) { return reach != SAME_VIEWS && reach != OTHER_IMAGES; }

static uint32_t group_of(enum reach reach, uint32_t texel)
{
    return in_groups(reach) ? texel / GROUP : 0;
}

/* The layers a group of passes draws to. */
static uint32_t group_layers(enum reach reach)
{
    return reach == FEWER_LAYERS || reach == OWN_LAYERS ? GROUP : 1;
}

/* How many of the sets have images of their own. */
static uint32_t image_sets(enum reach reach)
{
    if (reach == OTHER_IMAGES) return 2;
    return reach == ALIASED_IMAGES || reach == SPARSE_IMAGES ? GROUP : 1;
}

static VkImageCreateInfo image_info(enum reach reach)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = in_groups(reach) ? GROUPS * group_layers(reach) : 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };

    switch (reach)
    {
    case OTHER_FORMATS:
        info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        break;
    case FEWER_LAYERS:
        info.extent = (VkExtent3D){ 2 * SIZE, 2 * SIZE, 1 };
        info.mipLevels = 2;
        break;
    case ONLY_DEPTH:
        info.format = DEPTH_FORMAT;
        info.usage ^= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        break;
    case ALIASED_IMAGES:
        info.flags = VK_IMAGE_CREATE_ALIAS_BIT;
        break;
    case SPARSE_IMAGES:
        info.flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                     VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
        /* At least a tile, so that it is not in the mip tail. */
        info.extent = (VkExtent3D){ 128, 128, 1 };
        break;
    default:
        break;
    }
    return info;
}

/* What each pass of a group draws to. */
static bool create_sets(enum reach reach, struct set sets[GROUP])
{
    static const VkFormat formats[GROUP] = { FORMAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT,
                                             FORMAT };
    VkImageCreateInfo info = image_info(reach);
    uint32_t level = target_level(reach), layers = group_layers(reach), i, s, group;

    for (s = 0; s < GROUP; s++)
    {
        sets[s].format = reach == OTHER_FORMATS ? formats[s] : info.format;
        sets[s].layers = reach == FEWER_LAYERS ? GROUP - s : 1;
    }
    for (i = 0; i < target_count(reach); i++)
    {
        VkDeviceMemory memory = VK_NULL_HANDLE;

        for (s = 0; s < GROUP; s++)
        {
            if (s >= image_sets(reach))
                sets[s].images[i] = sets[s % image_sets(reach)].images[i];
            else if (!create_image(&info, &memory, &sets[s].images[i]))
                return false;
            for (group = 0; group < info.arrayLayers / layers; group++)
                if (!create_view(sets[s].images[i], sets[s].format, level,
                                 group * layers + s % layers, sets[s].layers,
                                 &sets[s].views[group][i]))
                    return false;
            if (reach == OTHER_IMAGES) memory = VK_NULL_HANDLE;
        }
    }
    return true;
}

static void full_barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = ALL | VK_PIPELINE_STAGE_2_HOST_BIT,
                                .srcAccessMask = ANY,
                                .dstStageMask = ALL | VK_PIPELINE_STAGE_2_HOST_BIT,
                                .dstAccessMask = ANY };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };

    vkCmdPipelineBarrier2(cmd, &info);
}

/* At most 1, for the depth, and exact. */
static float color_of(uint32_t target, uint32_t texel)
{
    return (float)(1 + target * TEXELS + texel) / (float)(2 * TARGETS * TEXELS);
}

static VkClearValue clear_value(VkFormat format, float color)
{
    VkClearValue value = { 0 };

    if (format == DEPTH_FORMAT)
        value.depthStencil.depth = color;
    else if (format == FORMAT)
        value.color.float32[0] = color;
    else
        memcpy(&value.color.uint32[0], &color, sizeof(color));
    return value;
}

static VkRenderingAttachmentInfo attachment(VkImageView view)
{
    return (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
}

/* Begins a pass on the targets of <texel>, which it loads and stores. */
static void begin_pass(VkCommandBuffer cmd, enum reach reach, const struct set sets[GROUP],
                       uint32_t texel, VkRenderingFlags flags)
{
    const struct set *set = &sets[texel % GROUP];
    VkRenderingAttachmentInfo attachments[TARGETS];
    /* All of the level, or KosmicKrisp has a barrier of its own. */
    uint32_t size = image_info(reach).extent.width >> target_level(reach);
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .flags = flags,
                             .renderArea = { .extent = { size, size } },
                             .layerCount = set->layers };
    uint32_t i;

    for (i = 0; i < target_count(reach); i++)
        attachments[i] = attachment(set->views[group_of(reach, texel)][i]);
    if (reach == ONLY_DEPTH)
    {
        info.pDepthAttachment = attachments;
        if (texel % GROUP == 0) info.pStencilAttachment = attachments;
    }
    else
    {
        info.colorAttachmentCount = TARGETS;
        info.pColorAttachments = attachments;
    }
    vkCmdBeginRendering(cmd, &info);
}

/* Draws <texel> for a while. It keeps its colors and gets <depth>. */
static void draw_slowly(VkCommandBuffer cmd, VkPipeline pipeline, uint32_t texel, float depth)
{
    VkRect2D rect = { { (int32_t)(texel % SIZE), (int32_t)(texel / SIZE) }, { 1, 1 } };
    struct slow slow = { ITERATIONS, depth, 0 };

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdPushConstants(cmd, slow_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(slow), &slow);
    vkCmdSetScissor(cmd, 0, 1, &rect);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

/* Clears <texel> in every target of the pass. */
static void clear_texel(VkCommandBuffer cmd, const struct test *t, const struct set sets[GROUP],
                        uint32_t texel)
{
    const struct set *set = &sets[texel % GROUP];
    VkClearAttachment clears[TARGETS];
    VkClearRect rect = { { { (int32_t)(texel % SIZE), (int32_t)(texel / SIZE) }, { 1, 1 } },
                         0,
                         set->layers };
    uint32_t i;

    for (i = 0; i < target_count(t->reach); i++)
        clears[i] = (VkClearAttachment){ t->reach == ONLY_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                : VK_IMAGE_ASPECT_COLOR_BIT,
                                         i, clear_value(set->format, color_of(i, texel)) };
    vkCmdClearAttachments(cmd, target_count(t->reach), clears, 1, &rect);
    if (t->reach == ONLY_DEPTH)
        draw_slowly(cmd, texel % GROUP ? slow_depth : slow_depth_stencil, texel,
                    color_of(0, texel));
    else if (set->format == FORMAT)
        draw_slowly(cmd, slow_color, texel, 0);
}

/* Ends the render encoder of the pass, and has the pass go on after a barrier
 * from the attachments to themselves. The second timestamp has a compute
 * encoder get that barrier. */
static void split_pass(VkCommandBuffer cmd, uint32_t texel)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                                .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                .dstAccessMask = VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };

    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, timestamps, texel);
    vkCmdPipelineBarrier2(cmd, &info);
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, timestamps,
                         PASSES + texel);
}

/* A pass that clears <texel> in every target and keeps the others. */
static void pass(VkCommandBuffer cmd, const struct test *t, const struct set sets[GROUP],
                 uint32_t texel)
{
    if (t->work == FILL_BETWEEN) vkCmdFillBuffer(cmd, other_buffer, 0, VK_WHOLE_SIZE, texel);
    begin_pass(cmd, t->reach, sets, texel, 0);
    if (t->work == SPLIT_INSIDE && texel % 2) split_pass(cmd, texel);
    clear_texel(cmd, t, sets, texel);
    if (t->work == SPLIT_INSIDE && texel % 2 == 0) split_pass(cmd, texel);
    vkCmdEndRendering(cmd);
}

static VkCommandBuffer begin(void)
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkCommandBuffer cmd = commands[command_count++];

    return ok(vkBeginCommandBuffer(cmd, &info), "vkBeginCommandBuffer") ? cmd : VK_NULL_HANDLE;
}

static bool end(VkCommandBuffer cmd)
{
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
}

/* Clears the images to 0 ahead of the passes. */
static bool record_clear(const VkImage *images, uint32_t count, bool depth)
{
    VkImageSubresourceRange range = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT |
                                                  VK_IMAGE_ASPECT_STENCIL_BIT
                                            : VK_IMAGE_ASPECT_COLOR_BIT,
                                      0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS };
    VkImageMemoryBarrier2 to_general[GROUP * TARGETS];
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .imageMemoryBarrierCount = count,
                              .pImageMemoryBarriers = to_general };
    VkClearColorValue zero = { 0 };
    VkClearDepthStencilValue zero_depth = { 0 };
    VkCommandBuffer cmd = begin();
    uint32_t i;

    if (!cmd) return false;
    for (i = 0; i < count; i++)
        to_general[i] =
            (VkImageMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                     .srcStageMask = ALL,
                                     .srcAccessMask = ANY,
                                     .dstStageMask = ALL,
                                     .dstAccessMask = ANY,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = images[i],
                                     .subresourceRange = range };
    vkCmdPipelineBarrier2(cmd, &info);
    for (i = 0; i < count; i++)
    {
        if (depth)
            vkCmdClearDepthStencilImage(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, &zero_depth, 1,
                                        &range);
        else
            vkCmdClearColorImage(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
        full_barrier(cmd);
    }
    vkCmdResetQueryPool(cmd, timestamps, 0, 2 * PASSES);
    full_barrier(cmd);
    return end(cmd);
}

static bool record_secondaries(const struct test *t, const struct set sets[GROUP])
{
    VkCommandBufferInheritanceInfo inherit = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO
    };
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                                      .pInheritanceInfo = &inherit };
    VkCommandBuffer cmd = begin();
    uint32_t i, j;

    if (!cmd) return false;
    for (i = 0; i < SECONDARIES; i++)
    {
        if (!ok(vkBeginCommandBuffer(secondaries[i], &info), "vkBeginCommandBuffer")) return false;
        for (j = 0; j < PASSES / SECONDARIES; j++)
            pass(secondaries[i], t, sets, i * (PASSES / SECONDARIES) + j);
        if (!end(secondaries[i])) return false;
    }
    vkCmdExecuteCommands(cmd, SECONDARIES, secondaries);
    return end(cmd);
}

/* Each command buffer but the last ends in a suspended pass, which the next one
 * resumes. The texel is cleared in either part. */
static bool record_suspended(const struct test *t, const struct set sets[GROUP])
{
    uint32_t i;

    for (i = 0; i <= PASSES; i++)
    {
        VkCommandBuffer cmd = begin();

        if (!cmd) return false;
        if (i)
        {
            begin_pass(cmd, t->reach, sets, i - 1, VK_RENDERING_RESUMING_BIT);
            if ((i - 1) % 2) clear_texel(cmd, t, sets, i - 1);
            vkCmdEndRendering(cmd);
        }
        if (i < PASSES)
        {
            begin_pass(cmd, t->reach, sets, i, VK_RENDERING_SUSPENDING_BIT);
            if (i % 2 == 0) clear_texel(cmd, t, sets, i);
            vkCmdEndRendering(cmd);
        }
        if (!end(cmd)) return false;
    }
    return true;
}

/* Records the passes, with no barrier between them, behind those on <before>. */
static bool record_passes(const struct test *t, const struct set sets[GROUP],
                          const struct set before[GROUP])
{
    VkCommandBuffer cmd;
    uint32_t i;

    if (t->split == SECONDARY) return record_secondaries(t, sets);
    if (t->split == SUSPEND) return record_suspended(t, sets);
    if (!(cmd = begin())) return false;
    for (i = 0; t->work == MANY_BEFORE && i < PASSES; i++)
    {
        begin_pass(cmd, OWN_LAYERS, before, i, 0);
        vkCmdEndRendering(cmd);
    }
    for (i = 0; i < PASSES; i++)
    {
        if (i && t->split != ONE_LIST && (!end(cmd) || !(cmd = begin()))) return false;
        pass(cmd, t, sets, i);
    }
    return end(cmd);
}

/* Copies SIZE x SIZE texels at <offset> in both directions of each image to the
 * buffer. */
static bool record_readback(const VkImage *images, uint32_t count, VkImageSubresourceLayers from,
                            int32_t offset)
{
    VkCommandBuffer cmd = begin();
    uint32_t i;

    if (!cmd) return false;
    full_barrier(cmd);
    for (i = 0; i < count; i++)
    {
        VkBufferImageCopy copy = { .bufferOffset = i * from.layerCount * TEXELS * sizeof(float),
                                   .imageSubresource = from,
                                   .imageOffset = { offset, offset, 0 },
                                   .imageExtent = { SIZE, SIZE, 1 } };

        vkCmdCopyImageToBuffer(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, texel_buffer, 1, &copy);
    }
    full_barrier(cmd);
    return end(cmd);
}

/* Submits what the case has recorded and waits for it. */
static bool submit_and_wait(bool one_by_one)
{
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    uint32_t i;

    submit.commandBufferCount = one_by_one ? 1 : command_count;
    for (i = 0; i < command_count; i += submit.commandBufferCount)
    {
        bool last = i + submit.commandBufferCount == command_count;

        submit.pCommandBuffers = &commands[i];
        if (!ok(vkQueueSubmit(queue, 1, &submit, last ? fence : VK_NULL_HANDLE), "vkQueueSubmit"))
            return false;
    }
    return ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

static bool start_case(void)
{
    command_count = 0;
    return ok(vkResetCommandPool(device, command_pool, 0), "vkResetCommandPool");
}

static int report(const char *name, uint32_t lost, uint32_t of, uint32_t barriers,
                  struct bounds bounds)
{
    bool counted = barriers >= bounds.min && barriers <= bounds.max;

    if (lost) printf("vkpassorder: %s: %u of %u texels lost\n", name, lost, of);
    if (barriers < bounds.min)
        printf("vkpassorder: %s: %u barriers, fewer than %u\n", name, barriers, bounds.min);
    if (barriers > bounds.max)
        printf("vkpassorder: %s: %u barriers, more than %u\n", name, barriers, bounds.max);
    if (!lost && counted) printf("vkpassorder: %s: ok\n", name);
    return lost || !counted;
}

/* Whether a pass clears <texel> in <layer> of an image of <set>. */
static bool is_drawn(enum reach reach, uint32_t set, uint32_t layer, uint32_t texel)
{
    if (texel >= PASSES) return false;
    if (reach == OTHER_IMAGES) return texel % 2 == set;
    if (reach == OWN_LAYERS) return texel == layer;
    if (reach == FEWER_LAYERS && layer % GROUP < texel % GROUP) return false;
    return group_of(reach, texel) == layer / group_layers(reach);
}

/* Runs a case of PASSES passes. Returns whether it lost colors or had a wrong
 * number of barriers, or -1 when it could not run. */
static int run_case(const struct test *t)
{
    bool depth = t->reach == ONLY_DEPTH;
    uint32_t count = target_count(t->reach), layers = image_info(t->reach).arrayLayers;
    /* Images in the same memory are read back once. */
    uint32_t images = t->reach == OTHER_IMAGES ? 2 * count : count;
    VkImageSubresourceLayers from = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                                      target_level(t->reach), 0, layers };
    uint32_t cleared = image_sets(t->reach) * count, lost = 0, barriers, i, layer, j;
    VkImage all[GROUP * TARGETS];
    struct set sets[GROUP], before[GROUP];

    if (!start_case() || !create_sets(t->reach, sets)) return -1;
    for (i = 0; i < image_sets(t->reach); i++)
        memcpy(all + i * count, sets[i].images, count * sizeof(*all));
    if (t->work == MANY_BEFORE)
    {
        if (!create_sets(OWN_LAYERS, before)) return -1;
        memcpy(all + cleared, before[0].images, TARGETS * sizeof(*all));
        cleared += TARGETS;
    }
    if (!record_clear(all, cleared, depth)) return -1;
    /* Its barriers are Vulkan's, which every driver has to pass on. */
    if (!barrier_count)
    {
        printf("vkpassorder: the counter sees no barriers of Metal's encoders\n");
        return -1;
    }
    barriers = barrier_count;
    if (!record_passes(t, sets, before)) return -1;
    barriers = barrier_count - barriers;
    if (!record_readback(all, images, from, 0) || !submit_and_wait(t->split == SUBMITS)) return -1;
    for (i = 0; i < images; i++)
        for (layer = 0; layer < layers; layer++)
            for (j = 0; j < TEXELS; j++)
            {
                bool drawn = is_drawn(t->reach, i / count, layer, j);
                float want = drawn ? color_of(i % count, j) : 0;

                lost += texel_map[(i * layers + layer) * TEXELS + j] != want;
            }
    return report(t->name, lost, images * PASSES, barriers, t->barriers);
}

/* Records, for each layer, a pass that resolves <samples> to it and, for
 * color, one that loads it and clears a texel. */
static bool record_resolves(bool depth, uint32_t size, uint32_t layer_count,
                            VkImageView samples[RESOLVE_LAYERS][TARGETS],
                            VkImageView layers[RESOLVE_LAYERS][TARGETS])
{
    VkRenderingAttachmentInfo attachments[TARGETS];
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = { .extent = { size, size } },
                             .layerCount = 1,
                             .colorAttachmentCount = depth ? 0 : TARGETS,
                             .pColorAttachments = attachments,
                             .pDepthAttachment = depth ? attachments : NULL };
    uint32_t count = depth ? 1 : TARGETS, layer, i;
    VkCommandBuffer cmd = begin();

    if (!cmd) return false;
    for (layer = 0; layer < layer_count; layer++)
    {
        VkClearRect rect = { { { (int32_t)(layer % SIZE), (int32_t)(layer / SIZE) }, { 1, 1 } },
                             0,
                             1 };
        VkClearAttachment clears[TARGETS];

        for (i = 0; i < count; i++)
        {
            attachments[i] = attachment(samples[layer][i]);
            attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[i].clearValue =
                clear_value(depth ? DEPTH_FORMAT : FORMAT, color_of(i, layer));
            attachments[i].resolveMode =
                depth ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_AVERAGE_BIT;
            attachments[i].resolveImageView = layers[layer][i];
            attachments[i].resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        }
        vkCmdBeginRendering(cmd, &info);
        /* In a tile with the texel that the next pass clears. */
        if (!depth) draw_slowly(cmd, slow_color_ms, layer ^ 1, 0);
        vkCmdEndRendering(cmd);
        if (depth) continue;
        for (i = 0; i < count; i++)
        {
            attachments[i] = attachment(layers[layer][i]);
            clears[i] =
                (VkClearAttachment){ VK_IMAGE_ASPECT_COLOR_BIT, i, clear_value(FORMAT, 1.0f) };
        }
        vkCmdBeginRendering(cmd, &info);
        vkCmdClearAttachments(cmd, count, clears, 1, &rect);
        vkCmdEndRendering(cmd);
    }
    return end(cmd);
}

/* Like run_case. */
static int run_resolve(const char *name, bool depth, struct bounds bounds)
{
    VkImageCreateInfo info = image_info(depth ? ONLY_DEPTH : SAME_VIEWS);
    VkImageSubresourceLayers from = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT,
                                      0, 0, depth ? DEPTH_RESOLVE_LAYERS : RESOLVE_LAYERS };
    VkImageView layers[RESOLVE_LAYERS][TARGETS], samples[RESOLVE_LAYERS][TARGETS];
    uint32_t count = depth ? 1 : TARGETS, size = depth ? DEPTH_RESOLVE_SIZE : SIZE;
    uint32_t lost = 0, barriers, i, layer, j;
    /* The targets first, then the multisampled images. */
    VkImage images[2 * TARGETS];

    if (!start_case()) return -1;
    info.extent = (VkExtent3D){ size, size, 1 };
    for (i = 0; i < count; i++)
    {
        VkDeviceMemory target_memory = VK_NULL_HANDLE, sample_memory = VK_NULL_HANDLE;

        info.arrayLayers = from.layerCount;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        if (!create_image(&info, &target_memory, &images[i])) return -1;
        /* The depth passes share one image, the color ones only a target. */
        if (depth) info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_4_BIT;
        if (!create_image(&info, &sample_memory, &images[count + i])) return -1;
        for (layer = 0; layer < from.layerCount; layer++)
            if (!create_view(images[i], info.format, 0, layer, 1, &layers[layer][i]) ||
                !create_view(images[count + i], info.format, 0, depth ? 0 : layer, 1,
                             &samples[layer][i]))
                return -1;
    }
    if (!record_clear(images, 2 * count, depth)) return -1;
    barriers = barrier_count;
    if (!record_resolves(depth, size, from.layerCount, samples, layers)) return -1;
    barriers = barrier_count - barriers;
    if (!record_readback(images, count, from, (int32_t)(size - SIZE)) || !submit_and_wait(false))
        return -1;
    for (i = 0; i < count; i++)
        for (layer = 0; layer < from.layerCount; layer++)
            for (j = 0; j < TEXELS; j++)
            {
                bool cleared = !depth && j == layer;
                float want = cleared ? 1.0f : color_of(i, layer);

                lost += texel_map[(i * from.layerCount + layer) * TEXELS + j] != want;
            }
    return report(name, lost, count * from.layerCount * TEXELS, barriers, bounds);
}

int main(int argc, char **argv)
{
    /* The engine name is what KosmicKrisp goes by. */
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkpassorder",
                              .pEngineName = "vkd3d",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    float *other_map;
    /* The load after each resolve waits for it. */
    const struct bounds resolves = AT_LEAST(RESOLVE_LAYERS);
    /* Each resolve waits for its pass, and the next pass for the resolve. */
    const struct bounds depth_resolves = AT_LEAST(2 * DEPTH_RESOLVE_LAYERS - 1);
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
        printf("vkpassorder: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkpassorder: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkpassorder: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !count_barriers() || !create_commands() || !create_pipelines() ||
        !create_buffer(TARGETS * MAX_LAYERS * TEXELS * sizeof(float), &texel_buffer,
                       &texel_map) ||
        !create_buffer(4096, &other_buffer, &other_map))
        return 2;

    for (i = 0; i < CASES + 2; i++)
    {
        int lost;

        memset(texel_map, 0xff, TARGETS * MAX_LAYERS * TEXELS * sizeof(float));
        if (i < CASES)
            lost = run_case(&cases[i]);
        else if (i == CASES)
            lost = run_resolve("resolve", false, resolves);
        else
            lost = run_resolve("resolve-depth", true, depth_resolves);
        if (lost < 0) return 2;
        failed += lost;
    }
    if (failed)
        printf("vkpassorder: FAIL, %d cases failed\n", failed);
    else
        printf("vkpassorder: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
