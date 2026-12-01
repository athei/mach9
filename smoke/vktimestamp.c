/*
 * vktimestamp <libvulkan.1.dylib> [<case>]: check that vkCmdWriteTimestamp2
 * with VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, outside and inside a render
 * pass, samples after the work recorded before it, and that every timestamp
 * of a long run is written. With <case>, only that case runs. The
 * specification writes the timestamp "when all previous commands have
 * completed executing as far as the specified pipeline stage"; a driver that
 * lets the timestamp run alongside earlier work reads a time that ends before
 * that work does, and every GPU timer built on it (D3D12 timestamp queries
 * under vkd3d-proton, GL_TIMESTAMP under Zink) reads short. A first timestamp
 * that waits for the work after it reads short as well, and the after-draw
 * case catches that.
 *
 * Each case records, in one command buffer: a timestamp, long work, the
 * case's boundary, and a second timestamp. The work is a dispatch of one
 * workgroup (vktimestamp.comp, a dependent chain of multiply-adds that leaves
 * most of the GPU idle, so a small dispatch next to it has room to run), or a
 * render pass with one draw that covers the TARGET_SIZE x TARGET_SIZE
 * framebuffer with a slow fragment shader (vkslowfs.frag). It compares three
 * intervals between the two timestamps:
 *
 *   empty      the same command buffer without the work
 *   reference  with a pipeline barrier from all commands to all commands
 *              right after the first timestamp and right before the second,
 *              which orders the work between them on any driver
 *   test       without those barriers: what the case checks
 *
 * Each of ROUNDS rounds runs the three and measures, by the CPU's clock, what
 * the work adds to the time from submit to fence. A round whose reference
 * covers less than RATIO of that, or whose test adds more than TEST_NOISE
 * times what the reference adds, is inconclusive (the machine was busy, or
 * the work did not run as sized) and is run once more; a round that misses
 * again is left out. A case fails when the median over the other rounds of
 * (test - empty) is less than RATIO of the work, and is inconclusive when
 * fewer than half of the rounds are left. RATIO is low on purpose: a
 * timestamp that does not wait for the work reads close to nothing of it.
 * The work is sized at start, by the CPU's clock, so that its command buffer
 * takes at least MIN_WORK_MS, doubling up to a cap per kind of work.
 *
 *   same-encoder        the second timestamp right after the dispatch
 *   after-render-pass   an empty render pass between the dispatch and the
 *                       second timestamp (KosmicKrisp then has ended the
 *                       compute encoder that ran the dispatch)
 *   after-draw          the work is the render pass with the draw, the
 *                       second timestamp right after it
 *   in-render-pass      the second timestamp is the first command of a
 *                       render pass after the dispatch (the reference's
 *                       barrier comes before that render pass)
 *   in-pass-after-dispatch
 *                       the second timestamp follows a short draw in a
 *                       render pass after the dispatch
 *   in-pass-after-copy  the work is COPY_BYTES buffer copies, the second
 *                       timestamp first in a render pass after them
 *   in-pass-after-render-pass
 *                       the work is the render pass with the draw, the
 *                       second timestamp first in a render pass after it
 *   in-pass-around-draw both timestamps in the render pass with the draw,
 *                       one before and one after it (the reference writes
 *                       them outside the render pass, with the barriers)
 *
 * Four cases compare exact results and take no time threshold:
 *
 *   consecutive  CONSECUTIVE timestamps at ALL_COMMANDS in a row outside a
 *                render pass; fails when one reads 0 or earlier than the one
 *                before (a Metal compute encoder at relaxed timestamp
 *                granularity performs only the first few writes)
 *   none-run     NONE_RUN timestamps at NONE in a row into one pool, then one
 *                at ALL_COMMANDS; fails when a query is unavailable after the
 *                fence, one of the first reads 0 or later than the last, or
 *                the last reads 0 (vkd3d-proton initializes a D3D12 timestamp
 *                query heap this way)
 *   none-run-interleaved
 *                as none-run, with the timestamps at NONE written into the
 *                even queries first and then into the odd ones, so the run
 *                is not one range of consecutive queries
 *   none-run-copied
 *                as none-run, then, after a barrier from all commands to the
 *                copy, a vkCmdCopyQueryPoolResults of all the queries with
 *                their availability in the same command buffer; also fails
 *                when the copy finds a query unavailable or copies a value
 *                other than what vkGetQueryPoolResults reads, so a driver
 *                that resolves the shared sample of the run late has to do
 *                so before that copy reads the queries
 *
 * Prints a line per case and a last line with the result, and exits with 0
 * when every case passed, 1 when one failed, else 2 when one could not run
 * or was inconclusive, work that cannot be made long enough included. A
 * failed submit, a fence not signaled within FENCE_TIMEOUT_NS or a failed
 * read of the results ends the run at once with 2, and so does a watchdog
 * that sees no submit finish within WATCHDOG_SECONDS; the last line says
 * why. Build it against the Vulkan headers (-I) the loader was built with.
 */
#define _POSIX_C_SOURCE 199309L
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

#include "vkslowfs.frag.h"
#include "vkslowfs.vert.h"
#include "vktimestamp.comp.h"

#define ROUNDS 7
#define SIZE_ROUNDS 3
#define RATIO 0.3
/* A round's test run may add at most this many times what its reference
 * adds; more means the machine was busy during it. */
#define TEST_NOISE 2.0
#define MIN_WORK_MS 10.0
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull
#define TARGET_SIZE 1024
#define CONSECUTIVE 64
#define NONE_RUN 4096
#define COPY_BYTES (64u << 20)
/* Work sizes: dispatch iterations, draw iterations per pixel, copies. The
 * first sizes that reach MIN_WORK_MS on an Apple M5 Max are 1 << 20, 1 << 14
 * and 32. */
#define DISPATCH_START (1u << 16)
#define DISPATCH_MAX (1u << 24)
#define DRAW_START 16u
#define DRAW_MAX (1u << 18)
#define COPY_START 1u
#define COPY_MAX 512u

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
    X(vkCreateShaderModule)                                                                        \
    X(vkDestroyShaderModule)                                                                       \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdDraw)                                                                                   \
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
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdCopyBuffer)                                                                             \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdCopyQueryPoolResults)                                                                   \
    X(vkMapMemory)                                                                                 \
    X(vkCmdWriteTimestamp2)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum boundary
{
    SAME_ENCODER,      /* the second timestamp right after the dispatch */
    AFTER_RENDER_PASS, /* an empty render pass, then the second timestamp */
    AFTER_DRAW,        /* the work is a render pass with a slow draw */
    IN_RENDER_PASS,    /* the second timestamp first in a render pass */
    IN_PASS_AFTER_DISPATCH,    /* a short draw, then the second timestamp */
    IN_PASS_AFTER_COPY,        /* copies, then the second timestamp in a pass */
    IN_PASS_AFTER_RENDER_PASS, /* the slow draw's pass, then a pass with it */
    IN_PASS_AROUND_DRAW,       /* both timestamps in the slow draw's pass */
};

/* Where render_pass() writes timestamps. */
enum ts_place
{
    TS_NONE,
    TS_FIRST,      /* the second timestamp before the draw */
    TS_AFTER_DRAW, /* the second timestamp after the draw */
    TS_AROUND,     /* the first before the draw, the second after it */
};

struct ts_case
{
    const char *name;
    enum boundary boundary;
};

static const struct ts_case cases[] = {
    { "same-encoder", SAME_ENCODER },
    { "after-render-pass", AFTER_RENDER_PASS },
    { "after-draw", AFTER_DRAW },
    { "in-render-pass", IN_RENDER_PASS },
    { "in-pass-after-dispatch", IN_PASS_AFTER_DISPATCH },
    { "in-pass-after-copy", IN_PASS_AFTER_COPY },
    { "in-pass-after-render-pass", IN_PASS_AFTER_RENDER_PASS },
    { "in-pass-around-draw", IN_PASS_AROUND_DRAW },
};
#define CASE_COUNT (sizeof(cases) / sizeof(cases[0]))

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static double timestamp_period_ns;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandPool command_pool;
static VkCommandBuffer cmd;
static VkFence fence;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static VkDescriptorPool descriptor_pool;
static VkDescriptorSet set;
static VkQueryPool queries;
static VkQueryPool many_queries;
static VkQueryPool none_queries;
static VkImage target;
static VkImageView target_view;
static VkPipelineLayout draw_layout;
static VkPipeline draw_pipeline;
static VkBuffer copy_src, copy_dst;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vktimestamp: %s failed: %d\n", what, (int)result);
    return false;
}

/* After a failed submit, wait or read the device cannot be used for the
 * next case: the command buffer and the fence may still be pending. */
static void could_not_run(const char *what)
{
    printf("vktimestamp: COULD NOT RUN, %s\n", what);
    exit(2);
}

static void watchdog(int sig)
{
    static const char message[] =
        "vktimestamp: COULD NOT RUN, no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* Arms the watchdog for WATCHDOG_SECONDS; each submit arms it again. */
static void start_watchdog(void)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
}

static double now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

/* Submits cmd and waits for its fence. Returns the CPU time from the submit
 * to the fence in ms; ends the run on a failure. */
static double submit_and_wait(void)
{
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    double start;

    alarm(WATCHDOG_SECONDS);
    start = now_ms();
    if (!ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit"))
        could_not_run("a submit failed");
    if (!ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        could_not_run("a fence was not signaled");
    return now_ms() - start;
}

/* submit_and_wait, then reads `count` timestamps of `pool` from `first` into
 * `out`, waiting for each to be available. Returns the CPU time from the
 * submit to the fence in ms; ends the run on a failure. */
static double submit_and_read(VkQueryPool pool, uint32_t first, uint32_t count, uint64_t *out)
{
    double wall = submit_and_wait();

    if (!ok(vkGetQueryPoolResults(device, pool, first, count, count * sizeof(*out), out,
                                  sizeof(*out), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
            "vkGetQueryPoolResults"))
        could_not_run("the timestamps could not be read");
    return wall;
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

static bool allocate(VkMemoryRequirements req, VkDeviceMemory *out)
{
    int type = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };

    if (type < 0)
    {
        printf("vktimestamp: no device-local memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features13 };
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enable13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vktimestamp: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("vktimestamp: device %s, driverVersion %#x, timestampPeriod %g ns\n", props.deviceName,
           props.driverVersion, props.limits.timestampPeriod);
    timestamp_period_ns = props.limits.timestampPeriod;
    if (!features13.synchronization2 || !features13.dynamicRendering)
    {
        printf("vktimestamp: the device lacks synchronization2 or dynamicRendering\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT) &&
            families[i].timestampValidBits)
            break;
    if (i == count)
    {
        printf("vktimestamp: no queue family with graphics, compute and timestamps\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_target(void)
{
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = VK_FORMAT_R8G8B8A8_UNORM,
                                     .extent = { TARGET_SIZE, TARGET_SIZE, 1 },
                                     .mipLevels = 1,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .tiling = VK_IMAGE_TILING_OPTIMAL,
                                     .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                                     .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                     .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R8G8B8A8_UNORM,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &image_info, NULL, &target), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, target, &req);
    if (!allocate(req, &memory) ||
        !ok(vkBindImageMemory(device, target, memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = target;
    return ok(vkCreateImageView(device, &view_info, NULL, &target_view), "vkCreateImageView");
}

static bool create_copy_buffer(VkBuffer *buffer)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = COPY_BYTES,
                                .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(req, &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory");
}

static bool create_draw_pipeline(void)
{
    VkShaderModuleCreateInfo vert_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vkslowfs_vert),
                                           .pCode = vkslowfs_vert };
    VkShaderModuleCreateInfo frag_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                           .codeSize = sizeof(vkslowfs_frag),
                                           .pCode = vkslowfs_frag };
    VkPushConstantRange push = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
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
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &input_assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic };
    bool created;

    if (!ok(vkCreatePipelineLayout(device, &layout_info, NULL, &draw_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateShaderModule(device, &vert_info, NULL, &vert), "vkCreateShaderModule") ||
        !ok(vkCreateShaderModule(device, &frag_info, NULL, &frag), "vkCreateShaderModule"))
        return false;
    stages[0].module = vert;
    stages[1].module = frag;
    info.layout = draw_layout;
    created = ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL,
                                           &draw_pipeline),
                 "vkCreateGraphicsPipelines");
    vkDestroyShaderModule(device, vert, NULL);
    vkDestroyShaderModule(device, frag, NULL);
    return created;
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
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vktimestamp_comp),
                                             .pCode = vktimestamp_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                        .maxSets = 1,
                                        .poolSizeCount = 1,
                                        .pPoolSizes = &size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                         .queryCount = 2 };
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = 32 * sizeof(uint32_t),
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkDescriptorBufferInfo descriptor = { .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &descriptor };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkBuffer buffer;
    VkShaderModule module;
    bool created;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = command_pool;
    if (!ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool") ||
        !ok(vkCreateQueryPool(device,
                              &(VkQueryPoolCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                 .queryCount = CONSECUTIVE },
                              NULL, &many_queries),
            "vkCreateQueryPool") ||
        !ok(vkCreateQueryPool(device,
                              &(VkQueryPoolCreateInfo){
                                 .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                 .queryType = VK_QUERY_TYPE_TIMESTAMP,
                                 .queryCount = NONE_RUN + 1 },
                              NULL, &none_queries),
            "vkCreateQueryPool") ||
        !ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool, NULL, &descriptor_pool),
            "vkCreateDescriptorPool") ||
        !ok(vkCreateBuffer(device, &buffer_info, NULL, &buffer), "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!allocate(req, &memory) ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory"))
        return false;
    set_alloc.descriptorPool = descriptor_pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    descriptor.buffer = buffer;
    write.dstSet = set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    if (!create_target() || !create_draw_pipeline() || !create_copy_buffer(&copy_src) ||
        !create_copy_buffer(&copy_dst) ||
        !ok(vkCreateShaderModule(device, &module_info, NULL, &module), "vkCreateShaderModule"))
        return false;
    pipeline_info.stage.module = module;
    pipeline_info.layout = pipeline_layout;
    created = ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                          &pipeline),
                 "vkCreateComputePipelines");
    vkDestroyShaderModule(device, module, NULL);
    return created;
}

static void all_commands_barrier(void)
{
    VkMemoryBarrier2 all = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                             .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                             .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                             .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                             .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT |
                                              VK_ACCESS_2_MEMORY_WRITE_BIT };
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &all };

    vkCmdPipelineBarrier2(cmd, &dependency);
}

static void target_to_attachment(void)
{
    VkImageMemoryBarrier2 to_attachment = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkDependencyInfo dependency = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = 1,
                                    .pImageMemoryBarriers = &to_attachment };

    vkCmdPipelineBarrier2(cmd, &dependency);
}

/* A render pass over the target, with the slow draw when `iterations` is not
 * 0, else empty, and timestamps where `place` says. */
static void render_pass(uint32_t iterations, enum ts_place place)
{
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = target_view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { TARGET_SIZE, TARGET_SIZE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };
    VkViewport viewport = { 0.0f, 0.0f, TARGET_SIZE, TARGET_SIZE, 0.0f, 1.0f };
    VkRect2D scissor = { { 0, 0 }, { TARGET_SIZE, TARGET_SIZE } };

    vkCmdBeginRendering(cmd, &rendering);
    if (place == TS_AROUND)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, 0);
    if (place == TS_FIRST)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, 1);
    if (iterations)
    {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pipeline);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        vkCmdPushConstants(cmd, draw_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4, &iterations);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    if (place == TS_AFTER_DRAW || place == TS_AROUND)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, 1);
    vkCmdEndRendering(cmd);
}

/* The CPU time from the submit to the fence of the last interval_ms. */
static double last_wall_ms;

/* Records and runs one interval and returns it in ms, or a negative value
 * when it could not be recorded. */
static double interval_ms(enum boundary boundary, uint32_t iterations, bool barrier)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    uint64_t stamps[2];

    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return -1.0;
    vkCmdResetQueryPool(cmd, queries, 0, 2);
    target_to_attachment();
    /* The reference of in-pass-around-draw writes its timestamps outside the
     * render pass, where the barriers can go. */
    bool outside = boundary != IN_PASS_AROUND_DRAW || barrier;
    if (outside) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, 0);
    if (barrier) all_commands_barrier();
    switch (boundary)
    {
    case AFTER_DRAW:
    case IN_PASS_AFTER_RENDER_PASS:
        render_pass(iterations, TS_NONE);
        break;
    case IN_PASS_AROUND_DRAW:
        render_pass(iterations, outside ? TS_NONE : TS_AROUND);
        break;
    case IN_PASS_AFTER_COPY:
        for (uint32_t i = 0; i < iterations; i++)
            vkCmdCopyBuffer(cmd, copy_src, copy_dst, 1, &(VkBufferCopy){ 0, 0, COPY_BYTES });
        break;
    default:
        if (!iterations) break;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set,
                                0, NULL);
        vkCmdPushConstants(cmd, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &iterations);
        vkCmdDispatch(cmd, 1, 1, 1);
        break;
    }
    if (boundary == AFTER_RENDER_PASS) render_pass(0, TS_NONE);
    if (barrier) all_commands_barrier();
    switch (boundary)
    {
    case IN_RENDER_PASS:
    case IN_PASS_AFTER_COPY:
    case IN_PASS_AFTER_RENDER_PASS:
        render_pass(0, TS_FIRST);
        break;
    case IN_PASS_AFTER_DISPATCH:
        render_pass(1, TS_AFTER_DRAW);
        break;
    default:
        if (outside) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, 1);
        break;
    }
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return -1.0;
    last_wall_ms = submit_and_read(queries, 0, 2, stamps);
    return (double)(int64_t)(stamps[1] - stamps[0]) * timestamp_period_ns / 1e6;
}

static int compare(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

static double median(double *v, int n)
{
    qsort(v, n, sizeof(*v), compare);
    return v[n / 2];
}

/* The work size whose command buffer for a case with `boundary` takes at
 * least MIN_WORK_MS from submit to fence, as the median of SIZE_ROUNDS runs,
 * or 0. Sized by the CPU's clock, not by the timestamps under test; the
 * median keeps one slow run on a busy machine from ending the search early.
 * The cap per kind of work bounds the search. */
static uint32_t size_work(const struct ts_case *c)
{
    enum boundary boundary = c->boundary;
    double wall[SIZE_ROUNDS];
    uint32_t iterations, start = DISPATCH_START, max = DISPATCH_MAX;
    int i;

    if (boundary == AFTER_DRAW || boundary == IN_PASS_AFTER_RENDER_PASS ||
        boundary == IN_PASS_AROUND_DRAW)
    {
        start = DRAW_START;
        max = DRAW_MAX;
    }
    if (boundary == IN_PASS_AFTER_COPY)
    {
        start = COPY_START;
        max = COPY_MAX;
    }
    for (iterations = start; iterations <= max; iterations <<= 1)
    {
        for (i = 0; i < SIZE_ROUNDS; i++)
        {
            if (interval_ms(boundary, iterations, true) < 0.0)
            {
                printf("vktimestamp: %s: could not run\n", c->name);
                return 0;
            }
            wall[i] = last_wall_ms;
        }
        if (median(wall, SIZE_ROUNDS) >= MIN_WORK_MS) return iterations;
    }
    printf("vktimestamp: %s: could not run, %u of its work take less than %g ms\n", c->name, max,
           MIN_WORK_MS);
    return 0;
}

static int run_case(const struct ts_case *c, uint32_t iterations)
{
    double covered[ROUNDS], e, r, t, wall_empty, wall_reference, wall_test;
    int i, attempt, rounds = 0, missed = 0;

    for (i = 0; i < ROUNDS; i++)
    {
        for (attempt = 0; attempt < 2; attempt++)
        {
            e = interval_ms(c->boundary, 0, false);
            wall_empty = last_wall_ms;
            r = interval_ms(c->boundary, iterations, true);
            wall_reference = last_wall_ms;
            t = interval_ms(c->boundary, iterations, false);
            wall_test = last_wall_ms;
            if (e < 0.0 || r < 0.0 || t < 0.0)
            {
                printf("vktimestamp: %s: could not run\n", c->name);
                return 2;
            }
            if (wall_reference - wall_empty > 0.0 && wall_test - wall_empty > 0.0 &&
                r - e >= RATIO * (wall_reference - wall_empty) &&
                wall_test - wall_empty <= TEST_NOISE * (wall_reference - wall_empty))
                break;
        }
        if (attempt == 2)
        {
            missed++;
            continue;
        }
        /* The part of what the work adds from submit to fence, by the CPU's
         * clock, that the test's timestamps cover. */
        covered[rounds++] = (t - e) / (wall_test - wall_empty);
    }
    if (rounds <= ROUNDS / 2)
    {
        printf("vktimestamp: %s: inconclusive, the reference covered less than %.1f of the work "
               "or the test took more than %.0f times as long as the reference in %d of %d "
               "rounds, also when run again\n",
               c->name, RATIO, TEST_NOISE, missed, ROUNDS);
        return 2;
    }
    t = median(covered, rounds);
    printf("vktimestamp: %s: %u iterations, the timestamps cover %.2f of the work (median of %d "
           "rounds, %d inconclusive): %s\n",
           c->name, iterations, t, rounds, missed,
           t >= RATIO ? "ok" : "FAIL, the work outlasts the timestamps");
    return t >= RATIO ? 0 : 1;
}

/* CONSECUTIVE timestamps in a row outside a render pass, in one command
 * buffer: each has to be written, so none may read 0 or go back in time. */
static int run_consecutive(void)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    uint64_t stamps[CONSECUTIVE];
    uint32_t i, bad = 0;

    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdResetQueryPool(cmd, many_queries, 0, CONSECUTIVE);
    for (i = 0; i < CONSECUTIVE; i++)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, many_queries, i);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return 2;
    submit_and_read(many_queries, 0, CONSECUTIVE, stamps);
    for (i = 0; i < CONSECUTIVE; i++)
        if (!stamps[i] || (i && stamps[i] < stamps[i - 1])) bad++;
    printf("vktimestamp: consecutive: %u of %u timestamps read 0 or earlier than the one "
           "before: %s\n",
           bad, CONSECUTIVE, bad ? "FAIL" : "ok");
    return bad ? 1 : 0;
}

enum none_mode
{
    NONE_IN_ORDER,    /* none-run: queries 0 to NONE_RUN - 1 in order */
    NONE_INTERLEAVED, /* none-run-interleaved: the even queries, then the odd */
    NONE_COPIED,      /* none-run-copied: in order, then vkCmdCopyQueryPoolResults
                       * of them all in the same command buffer */
};

static const char *const none_names[] = { "none-run", "none-run-interleaved",
                                          "none-run-copied" };
#define NONE_COUNT (sizeof(none_names) / sizeof(none_names[0]))

/* The none-run cases read each query as its value and its availability, 64
 * bits each: a query a driver leaves unavailable then fails the case by name
 * instead of blocking the read. */
#define NONE_STRIDE (2 * sizeof(uint64_t))
#define NONE_RESULT_FLAGS (VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT)

/* The buffer none-run-copied copies the timestamps into, host-visible. */
static uint64_t *none_copy_map;
static VkBuffer none_copy;

static bool create_none_copy(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = (NONE_RUN + 1) * NONE_STRIDE,
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    int type;

    if (!ok(vkCreateBuffer(device, &info, NULL, &none_copy), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, none_copy, &req);
    type = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0)
    {
        printf("vktimestamp: no host-visible memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindBufferMemory(device, none_copy, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&none_copy_map),
              "vkMapMemory");
}

/* NONE_RUN timestamps at NONE in a row into one pool, then one at
 * ALL_COMMANDS, in one command buffer: each has to be available and written,
 * none of the first may read later than the last. With NONE_COPIED, the copy
 * in the command buffer has to read every query available, with the value
 * vkGetQueryPoolResults reads. */
static int run_none_run(enum none_mode mode)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    /* Value and availability of each query. */
    static uint64_t stamps[2 * (NONE_RUN + 1)];
    const uint64_t last = 2 * NONE_RUN;
    uint32_t i, q, bad = 0, unavailable = 0, copy_bad = 0;
    VkResult res;

    if (mode == NONE_COPIED && !none_copy && !create_none_copy()) return 2;
    if (mode == NONE_COPIED) memset(none_copy_map, 0, (NONE_RUN + 1) * NONE_STRIDE);
    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdResetQueryPool(cmd, none_queries, 0, NONE_RUN + 1);
    for (i = 0; i < NONE_RUN; i++)
    {
        q = i;
        if (mode == NONE_INTERLEAVED)
            q = i < NONE_RUN / 2 ? 2 * i : 2 * (i - NONE_RUN / 2) + 1;
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_NONE, none_queries, q);
    }
    vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, none_queries, NONE_RUN);
    if (mode == NONE_COPIED)
    {
        /* The copy runs after every timestamp before it, so it reads them
         * without VK_QUERY_RESULT_WAIT_BIT, which would wait on the GPU for
         * a query a driver left unavailable; the host reads the copy after
         * the fence. */
        VkMemoryBarrier2 barriers[2] = {
            { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
              .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
              .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT },
            { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
              .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
              .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
              .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
              .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT },
        };
        VkDependencyInfo before_copy = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                         .memoryBarrierCount = 1,
                                         .pMemoryBarriers = &barriers[0] };
        VkDependencyInfo to_host = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                     .memoryBarrierCount = 1,
                                     .pMemoryBarriers = &barriers[1] };

        vkCmdPipelineBarrier2(cmd, &before_copy);
        vkCmdCopyQueryPoolResults(cmd, none_queries, 0, NONE_RUN + 1, none_copy, 0, NONE_STRIDE,
                                  NONE_RESULT_FLAGS);
        vkCmdPipelineBarrier2(cmd, &to_host);
    }
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return 2;
    submit_and_wait();
    /* VK_NOT_READY says that some query is unavailable, which is counted
     * below. */
    res = vkGetQueryPoolResults(device, none_queries, 0, NONE_RUN + 1, sizeof(stamps), stamps,
                                NONE_STRIDE, NONE_RESULT_FLAGS);
    if (res != VK_NOT_READY && !ok(res, "vkGetQueryPoolResults"))
        could_not_run("the timestamps could not be read");
    for (i = 0; i <= NONE_RUN; i++)
        if (!stamps[2 * i + 1]) unavailable++;
    for (i = 0; i < NONE_RUN; i++)
        if (!stamps[2 * i] || stamps[2 * i] > stamps[last]) bad++;
    if (!stamps[last]) bad++;
    for (i = 0; mode == NONE_COPIED && i <= NONE_RUN; i++)
        if (!none_copy_map[2 * i + 1] || none_copy_map[2 * i] != stamps[2 * i]) copy_bad++;
    if (mode == NONE_COPIED)
        printf("vktimestamp: %s: %u of %u timestamps unavailable, %u read 0 or later than the "
               "last, %u copied unavailable or differently: %s\n",
               none_names[mode], unavailable, NONE_RUN + 1, bad, copy_bad,
               unavailable || bad || copy_bad ? "FAIL" : "ok");
    else
        printf("vktimestamp: %s: %u of %u timestamps unavailable, %u read 0 or later than the "
               "last: %s\n",
               none_names[mode], unavailable, NONE_RUN + 1, bad,
               unavailable || bad ? "FAIL" : "ok");
    return unavailable || bad || copy_bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vktimestamp",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    const char *only = argc == 3 ? argv[2] : NULL;
    uint32_t iterations;
    int status = 0, result, failed = 0, not_run = 0;
    size_t i;
    void *loader;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2 && argc != 3)
    {
        printf("usage: %s <libvulkan.1.dylib> [<case>]\n", argv[0]);
        return 2;
    }
    if (only)
    {
        bool known = !strcmp(only, "consecutive");
        for (i = 0; i < NONE_COUNT; i++)
            if (!strcmp(only, none_names[i])) known = true;
        for (i = 0; i < CASE_COUNT; i++)
            if (!strcmp(only, cases[i].name)) known = true;
        if (!known)
        {
            printf("vktimestamp: COULD NOT RUN, no case named %s\n", only);
            return 2;
        }
    }
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vktimestamp: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vktimestamp: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vktimestamp: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_objects())
    {
        printf("vktimestamp: COULD NOT RUN, no device\n");
        return 2;
    }

    for (i = 0; i < CASE_COUNT + 1 + NONE_COUNT; i++)
    {
        const size_t ncases = CASE_COUNT;
        const char *name = i < ncases ? cases[i].name
                           : i == ncases ? "consecutive"
                                         : none_names[i - ncases - 1];
        if (only && strcmp(only, name)) continue;
        if (i == ncases)
            result = run_consecutive();
        else if (i > ncases)
            result = run_none_run((enum none_mode)(i - ncases - 1));
        else if (!(iterations = size_work(&cases[i])))
            result = 2;
        else
            result = run_case(&cases[i], iterations);
        if (result == 1) failed++;
        if (result == 2) not_run++;
    }
    status = failed ? 1 : not_run ? 2 : 0;
    if (failed)
        printf("vktimestamp: FAIL, %d cases failed, %d could not run\n", failed, not_run);
    else if (not_run)
        printf("vktimestamp: COULD NOT RUN, %d cases could not run or were inconclusive\n",
               not_run);
    else
        printf("vktimestamp: PASS\n");
    return status;
}
