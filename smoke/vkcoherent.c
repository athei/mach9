/*
 * vkcoherent <libvulkan.1.dylib>: check that workgroups that wait for each
 * other's stores to coherent memory finish, as those that cull for Unreal
 * Engine 5's Nanite do (#170). KosmicKrisp had six faults that kept them
 * waiting, and one that kept a shader from compiling. Each has its rounds:
 *
 * - "scans": the loop has a subgroup prefix sum. Lowered to shuffles, it let
 *   the workgroups that wait keep others, that had work, from running. The
 *   driver now starts these workgroups in parts, which can hide that fault.
 * - "loads": the loop has only barriers of the workgroup's memory. Metal's
 *   coherent loads then did not see another workgroup's store any more.
 * - "busy": each node has much to compute, with values that stay in registers
 *   over the loop, and buffer accesses are robust (vkbusyqueue.comp). If all
 *   4096 workgroups start at one time, those that wait keep one that has work
 *   from running. KosmicKrisp now starts 4 a GPU core at one time, also when
 *   the dispatch is indirect or conditional rendering makes it so (#653).
 * - "meeting": not a fault. All workgroups wait until the last has started, so
 *   KosmicKrisp must not start them in parts. It has 8 a core, which can all
 *   run at one time, and is left out where the system does not tell the cores.
 * - "numbers": not a fault. "busy" with 8 workgroups a core that read their
 *   number and how many there are, which parts would change.
 * - "image", "texels": the loop loads from a coherent image or texel buffer
 *   (#523). Metal's loads then saw another workgroup's store after tens of
 *   thousands of turns, or not at all.
 * - "image view", "texels view", "words view": the loop loads from the image, the
 *   texel buffer or a storage buffer through a second, read-only variable, also
 *   with the Vulkan memory model (#624). The load was done once, before the loop.
 * - "lock", "tickets", "shared": the invocations of a workgroup wait for a lock,
 *   and each releases it and leaves the loop with a break (#524). Metal ran the
 *   release after the loop, when all threads of the SIMD-group had left it, so
 *   those that waited for the lock never did. The rounds wait with a
 *   compare-exchange, a coherent load and a load of shared memory.
 * - "result": the invocations count up a word with a compare-exchange in a loop
 *   and use its result after the loop (#615). Metal's compiler refused the
 *   shader, as its MSL declared the result in the loop.
 * - "messages": the workgroups do not wait, but pass messages with a group
 *   barrier that has the memory scope of the device (vkmessages.comp). Metal's
 *   barrier had the scope of the workgroup, so another one could read a mark and
 *   then an old message (#652). KosmicKrisp's workaround 18 hid that, and is off
 *   for these barriers on M5 now. The messages have 64 bits, with which every
 *   round showed the fault, so the round needs shaderInt64.
 *
 * The GPU writes the arguments of the indirect dispatches right before them.
 *
 * Each round of "scans", "loads", "busy" and "numbers" walks a tree of NODES
 * nodes, whose numbers the workgroups hand each other in a coherent buffer. Every
 * node has to be visited once, none may be open, and no workgroup may have given
 * up. With a lock and in "result" each invocation has to count up its workgroup's
 * word (vklock.comp).
 * In "image" to "words view" each workgroup waits for the one before it
 * (vkcoherentimage.comp), and none may have given up: on an M5 Max with macOS
 * 27.3 such a wait took at least 62014 turns with the fault and at most 621
 * without, and the limit is 32768. In "messages" some marks have to be read, and
 * no message may be older than its mark. The shaders give up after a bounded
 * number of turns, some 20 ms on an M5 Max, so a fault fails the check and does
 * not hang the GPU.
 *
 * Prints a line per round. Exits with 2 when a round cannot run (a failed
 * setup, submit or wait) or the watchdog fires, else with 1 when a round has
 * a wrong result, 0 otherwise. Build it against the Vulkan headers (-I) the
 * loader was built with, together with gpucores.m and with the frameworks
 * Foundation, IOKit and Metal.
 *
 * vkcoherent.comp.h, vkbusyqueue.comp.h, vkmeet.comp.h and vkmessages.comp.h are
 * the SPIR-V of the shader each is named for:
 * glslangValidator -V --target-env vulkan1.3 --vn <name>_comp -o <name>.comp.h <name>.comp
 * vkbusyqueue-numbers.comp.h is vkbusyqueue.comp with -DNUMBERS and the name
 * vkbusyqueue_numbers_comp.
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
#include <unistd.h>

#include "vkbusyqueue-numbers.comp.h"
#include "vkbusyqueue.comp.h"
#include "vkcoherent.comp.h"
#include "vkcoherentimage-model.comp.h"
#include "vkcoherentimage.comp.h"
#include "vklock.comp.h"
#include "vkmeet.comp.h"
#include "vkmessages.comp.h"

uint32_t gpu_cores(void); /* gpucores.m */

#define NODES 4194304u /* of the tree */
#define TURN_LIMIT 4194304u /* of all workgroups together */
#define CHAIN 64 /* workgroups in a chain, or with a lock each */
#define LOCAL_SIZE 64u /* as in vklock.comp */
#define A_CORE 0x80000000u /* groups of a round that are for each core of the GPU */
#define MAX_NUMBERS 2048u /* workgroups in "numbers" */
#define WAIT_NS 3000000000ull
#define WATCHDOG_SECONDS 8

enum
{
    LOADS,
    SCANS,
    BUSY,
    NUMBERS,
    MEETING,
    IMAGE,
    TEXELS,
    IMAGE_VIEW,
    TEXELS_VIEW,
    WORDS_VIEW,
    IMAGE_VIEW_MODEL,
    TEXELS_VIEW_MODEL,
    WORDS_VIEW_MODEL,
    LOCK,
    TICKETS,
    SHARED,
    RESULT,
    MESSAGES,
    PIPELINES
};

/* What a pipeline is: its shader and the value of the shader's constant. */
static const struct
{
    const char *name;
    const uint32_t *code;
    size_t size;
    uint32_t constant;
} kinds[PIPELINES] = {
    [LOADS] = { "loads", vkcoherent_comp, sizeof(vkcoherent_comp), 0 },
    [SCANS] = { "scans", vkcoherent_comp, sizeof(vkcoherent_comp), 1 },
    [BUSY] = { "busy", vkbusyqueue_comp, sizeof(vkbusyqueue_comp), 0 },
    [NUMBERS] = { "numbers", vkbusyqueue_numbers_comp, sizeof(vkbusyqueue_numbers_comp), 0 },
    [MEETING] = { "meeting", vkmeet_comp, sizeof(vkmeet_comp), 0 },
    [IMAGE] = { "image", vkcoherentimage_comp, sizeof(vkcoherentimage_comp), 0 },
    [TEXELS] = { "texels", vkcoherentimage_comp, sizeof(vkcoherentimage_comp), 1 },
    [IMAGE_VIEW] = { "image view", vkcoherentimage_comp, sizeof(vkcoherentimage_comp), 2 },
    [TEXELS_VIEW] = { "texels view", vkcoherentimage_comp, sizeof(vkcoherentimage_comp), 3 },
    [WORDS_VIEW] = { "words view", vkcoherentimage_comp, sizeof(vkcoherentimage_comp), 4 },
    [IMAGE_VIEW_MODEL] = { "image view, memory model", vkcoherentimage_model_comp,
                           sizeof(vkcoherentimage_model_comp), 2 },
    [TEXELS_VIEW_MODEL] = { "texels view, memory model", vkcoherentimage_model_comp,
                            sizeof(vkcoherentimage_model_comp), 3 },
    [WORDS_VIEW_MODEL] = { "words view, memory model", vkcoherentimage_model_comp,
                           sizeof(vkcoherentimage_model_comp), 4 },
    [LOCK] = { "lock", vklock_comp, sizeof(vklock_comp), 0 },
    [TICKETS] = { "tickets", vklock_comp, sizeof(vklock_comp), 1 },
    [SHARED] = { "shared", vklock_comp, sizeof(vklock_comp), 2 },
    [RESULT] = { "result", vklock_comp, sizeof(vklock_comp), 3 },
    [MESSAGES] = { "messages", vkmessages_comp, sizeof(vkmessages_comp), 0 },
};

/* How a round starts its workgroups. PREDICATED is a direct dispatch under a condition that holds. */
enum { DIRECT, INDIRECT, PREDICATED };
static const char *const starts[] = { "", " indirect", " predicated" };

static const struct
{
    int pipeline;
    uint32_t groups;
    int start;
} rounds[] = { { SCANS, 4096 },    { SCANS, 4096 },    { LOADS, 1440 },   { LOADS, 4096 },
               { MEETING, A_CORE | 8 },
               { MEETING, A_CORE | 8, INDIRECT },
               { IMAGE, CHAIN },   { IMAGE, CHAIN },   { TEXELS, CHAIN }, { TEXELS, CHAIN },
               { IMAGE_VIEW, CHAIN },
               { TEXELS_VIEW, CHAIN },
               { WORDS_VIEW, CHAIN },
               { IMAGE_VIEW_MODEL, CHAIN },
               { TEXELS_VIEW_MODEL, CHAIN },
               { WORDS_VIEW_MODEL, CHAIN },
               { LOCK, CHAIN },    { LOCK, CHAIN },    { TICKETS, CHAIN },
               { TICKETS, CHAIN }, { SHARED, CHAIN },  { SHARED, CHAIN },
               { RESULT, CHAIN },  { RESULT, CHAIN },
               { MESSAGES, A_CORE | 2 },
               { BUSY, 4096 },     { BUSY, 4096 },     { BUSY, 4096 },
               { BUSY, 4096, INDIRECT },
               { BUSY, 4096, INDIRECT },
               { BUSY, 4096, INDIRECT },
               { BUSY, 4096, PREDICATED },
               { NUMBERS, A_CORE | 8, INDIRECT } };

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures)                                                                 \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkDestroyDevice)                                                                             \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateBufferView)                                                                          \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdUpdateBuffer)                                                                           \
    X(vkCmdBeginConditionalRenderingEXT)                                                           \
    X(vkCmdEndConditionalRenderingEXT)                                                             \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdDispatchIndirect)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The State buffer of vkcoherentimage.comp and vklock.comp. */
struct state
{
    uint32_t taken, filled, pending, turns, gave_up;
};

/* The words of the first buffer of vkcoherent.comp and vkbusyqueue.comp. */
enum
{
    NODE_COUNT = 0,
    TREE_TURN_LIMIT = 1,
    STEP_FACTOR = 2,
    STEP_ADDEND = 3,
    GRID = 4,
    OPEN_NODES = 128 / 4,
    PLACES_FILLED = 256 / 4,
    PLACES_CLAIMED = 384 / 4,
    TREE_TURNS = 512 / 4,
    TREE_GROUPS_STOPPED = 640 / 4,
    HELD_CHANGED = 768 / 4,
    HELD_SOURCE = 896 / 4,
    COUNTERS = 1152 / 4, /* the end of what every round has */
    GRIDS_WRONG = 1152 / 4,
    GROUP_STARTS = 1280 / 4,
    STATE_WORDS = GROUP_STARTS + MAX_NUMBERS
};

/* The words of the buffer of vkmeet.comp. */
enum
{
    GROUP_COUNT = 0,
    MEET_LIMIT = 1,
    GROUPS_ARRIVED = 128 / 4,
    MEET_TURNS = 256 / 4,
    MEET_STOPPED = 384 / 4
};

/* The words of the first buffer of vkmessages.comp. */
enum { MARKS_READ, STALE_MESSAGES, MOST_BEHIND };

/* The bindings, buffers but for the image between them. The last is VISITS again. */
enum { STATE, QUEUE, VISITS, CHAIN_IMAGE, CHAIN_BUFFER, VISITS_VIEW, BINDINGS };

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static bool has_int64;
static void *maps[BINDINGS];
static VkImage image;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipelines[PIPELINES];
static VkDescriptorSet set;
static VkCommandBuffer cmd;
static VkFence fence;

/* What a dispatch reads that is not direct, written by the command buffer. */
struct arguments
{
    VkDispatchIndirectCommand groups;
    uint32_t condition;
};
static VkBuffer arguments;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkcoherent: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkcoherent: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* The rounds "busy" and "numbers" need robust buffer accesses. They change every
 * shader, so these two have a device of their own, with conditional rendering. */
static bool is_robust(int pipeline)
{
    return pipeline == BUSY || pipeline == NUMBERS;
}

static bool create_device(bool robust)
{
    static const char *const extensions[] = { VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
                                              VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME };
    VkPhysicalDeviceFeatures features = { .robustBufferAccess = robust };
    VkPhysicalDeviceFeatures supported;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
        .conditionalRendering = VK_TRUE
    };
    VkPhysicalDeviceRobustness2FeaturesEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .pNext = &conditional,
        .robustBufferAccess2 = VK_TRUE,
        .nullDescriptor = VK_TRUE
    };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan12Features use12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = robust ? &robustness : NULL,
        .vulkanMemoryModel = VK_TRUE
    };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &use12,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = robust ? 2 : 0,
                                .ppEnabledExtensionNames = extensions,
                                .pEnabledFeatures = &features };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkcoherent: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkcoherent: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures(physical, &supported);
    has_int64 = features.shaderInt64 = supported.shaderInt64;
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (queue_family < count && !(families[queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        queue_family++;
    if (queue_family == count)
    {
        printf("vkcoherent: no queue family with compute\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* A mapped buffer, left to the end of the process. */
static bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer, void **map)
{
    const VkMemoryPropertyFlags flags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i = 0;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    while (i < types.memoryTypeCount && (!(req.memoryTypeBits & (1u << i)) ||
                                         (types.memoryTypes[i].propertyFlags & flags) != flags))
        i++;
    if (i == types.memoryTypeCount)
    {
        printf("vkcoherent: no host-visible coherent memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

/* The image of the chain, a texel a workgroup, left to the end of the process. */
static bool create_image(VkImageView *view)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_R32_UINT,
                               .extent = { CHAIN, 1, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = info.format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image, &req);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = (uint32_t)__builtin_ctz(req.memoryTypeBits);
    view_info.image = image;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, view), "vkCreateImageView");
}

static bool create_pipelines(bool robust)
{
    static const VkDeviceSize sizes[BINDINGS] = { [STATE] = STATE_WORDS * sizeof(uint32_t),
                                                  [QUEUE] = NODES * sizeof(uint32_t),
                                                  [VISITS] = NODES * sizeof(uint32_t),
                                                  [CHAIN_BUFFER] = CHAIN * sizeof(uint32_t) };
    static const VkDescriptorType types[BINDINGS] = {
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
    };
    VkDescriptorSetLayoutBinding bindings[BINDINGS];
    VkDescriptorBufferInfo buffers[BINDINGS] = { 0 };
    VkDescriptorImageInfo image_info = { .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkBufferViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
                                         .format = VK_FORMAT_R32_UINT,
                                         .range = VK_WHOLE_SIZE };
    VkBufferView view;
    VkWriteDescriptorSet writes[BINDINGS];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BINDINGS,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize pool_sizes[] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 3,
                                             .pPoolSizes = pool_sizes };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    VkSpecializationMapEntry constant = { .constantID = 0, .size = sizeof(kinds[0].constant) };
    VkSpecializationInfo constants = { .mapEntryCount = 1,
                                       .pMapEntries = &constant,
                                       .dataSize = sizeof(kinds[0].constant) };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main",
                   .pSpecializationInfo = &constants },
    };
    VkCommandPoolCreateInfo cmd_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                              .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                              .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkBufferUsageFlags argument_usage =
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkDescriptorPool pool;
    VkCommandPool cmd_pool;
    void *map;
    uint32_t i;

    if (robust) argument_usage |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    if (!create_buffer(sizeof(struct arguments), argument_usage, &arguments, &map)) return false;
    memset(map, 0, sizeof(struct arguments));

    for (i = 0; i < BINDINGS; i++)
    {
        VkBufferUsageFlags usage = i == CHAIN_BUFFER ? VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT
                                                     : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;

        bindings[i] = (VkDescriptorSetLayoutBinding){ i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT,
                                                      NULL };
        buffers[i].range = VK_WHOLE_SIZE;
        if (i == VISITS_VIEW)
            buffers[i] = buffers[VISITS];
        else if (i != CHAIN_IMAGE && !create_buffer(sizes[i], usage, &buffers[i].buffer, &maps[i]))
            return false;
    }
    view_info.buffer = buffers[CHAIN_BUFFER].buffer;
    if (!create_image(&image_info.imageView) ||
        !ok(vkCreateBufferView(device, &view_info, NULL, &view), "vkCreateBufferView") ||
        !ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    for (i = 0; i < BINDINGS; i++)
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstSet = set,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = types[i],
                                            .pBufferInfo = &buffers[i],
                                            .pImageInfo = &image_info,
                                            .pTexelBufferView = &view };
    vkUpdateDescriptorSets(device, BINDINGS, writes, 0, NULL);

    pipeline_info.layout = pipeline_layout;
    for (i = 0; i < PIPELINES; i++)
    {
        if (is_robust((int)i) != robust || (i == MESSAGES && !has_int64)) continue;
        constants.pData = &kinds[i].constant;
        module_info.codeSize = kinds[i].size;
        module_info.pCode = kinds[i].code;
        if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
                "vkCreateShaderModule") ||
            !ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                         &pipelines[i]),
                "vkCreateComputePipelines"))
            return false;
    }
    if (!ok(vkCreateCommandPool(device, &cmd_pool_info, NULL, &cmd_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = cmd_pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

/* Clears the image of the chain for a dispatch. */
static void clear_image(void)
{
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    const VkClearColorValue zero = { 0 };
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = range };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         NULL, 0, NULL, 1, &barrier);
    vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                         0, NULL, 0, NULL, 1, &barrier);
}

static bool is_tree(int pipeline)
{
    return pipeline == LOADS || pipeline == SCANS || is_robust(pipeline);
}

/* Fills the buffers for a round. A place without a node is 0, the root is 1. */
static void prepare(int pipeline, uint32_t count, const VkDispatchIndirectCommand *grid)
{
    uint32_t *words = maps[STATE];
    uint32_t i;

    memset(maps[STATE], 0, STATE_WORDS * sizeof(uint32_t));
    memset(maps[QUEUE], 0, NODES * sizeof(uint32_t));
    memset(maps[VISITS], 0, NODES * sizeof(uint32_t));
    memset(maps[CHAIN_BUFFER], 0, CHAIN * sizeof(uint32_t));
    if (is_tree(pipeline))
    {
        words[NODE_COUNT] = NODES;
        words[TREE_TURN_LIMIT] = TURN_LIMIT;
        words[OPEN_NODES] = words[PLACES_FILLED] = 1;
        *(uint32_t *)maps[QUEUE] = 1;
        /* With these the steps for a node end at its own number again. */
        words[STEP_FACTOR] = 0x00400001;
        words[STEP_ADDEND] = 0x5ac00000;
        memcpy(&words[GRID], grid, sizeof(*grid));
        for (i = HELD_SOURCE; i < COUNTERS; i++) words[i] = (i + 1) * 0x9e3779b9u;
    }
    else if (pipeline == MEETING)
    {
        words[GROUP_COUNT] = count;
        words[MEET_LIMIT] = TURN_LIMIT;
    }
    else if (pipeline != MESSAGES)
    {
        *(struct state *)maps[STATE] = (struct state){ .filled = 1, .pending = 1 };
    }
}

static int check_tree(int pipeline, uint32_t count, int start)
{
    const volatile uint32_t *words = maps[STATE];
    const uint32_t *visits = maps[VISITS];
    uint32_t i, wrong = 0, misnumbered = words[GRIDS_WRONG];
    bool good;

    if (pipeline == NUMBERS)
        for (i = 0; i < count; i++) misnumbered += words[GROUP_STARTS + i] != 1;
    for (i = 0; i < NODES; i++) wrong += visits[i] != 1;
    good = !wrong && !misnumbered && !words[TREE_GROUPS_STOPPED] && !words[OPEN_NODES] &&
           !words[HELD_CHANGED] && words[PLACES_FILLED] == NODES &&
           words[PLACES_CLAIMED] == NODES + count * LOCAL_SIZE;
    printf("vkcoherent: %s%s, %u groups: %s, %u turns, %u groups gave up, %u nodes open, "
           "%u of %u not visited once, %u places claimed, %u kept words changed, "
           "%u group numbers or counts wrong\n",
           kinds[pipeline].name, starts[start], count, good ? "ok" : "wrong", words[TREE_TURNS],
           words[TREE_GROUPS_STOPPED], words[OPEN_NODES], wrong, NODES,
           words[PLACES_CLAIMED], words[HELD_CHANGED], misnumbered);
    return good ? 0 : 1;
}

static int check_meeting(uint32_t count, int start)
{
    const volatile uint32_t *words = maps[STATE];
    const bool good = !words[MEET_STOPPED] && words[GROUPS_ARRIVED] == count;

    printf("vkcoherent: %s%s, %u groups: %s, %u turns, %u groups gave up, %u arrived\n",
           kinds[MEETING].name, starts[start], count, good ? "ok" : "wrong", words[MEET_TURNS],
           words[MEET_STOPPED], words[GROUPS_ARRIVED]);
    return good ? 0 : 1;
}

static int check_messages(uint32_t count)
{
    const volatile uint32_t *words = maps[STATE];
    const bool good = words[MARKS_READ] && !words[STALE_MESSAGES];

    printf("vkcoherent: %s, %u groups: %s, %u marks read before the last, %u messages older than "
           "their mark, at most %u turns\n",
           kinds[MESSAGES].name, count, good ? "ok" : "wrong", words[MARKS_READ],
           words[STALE_MESSAGES], words[MOST_BEHIND]);
    return good ? 0 : 1;
}

/* Records the dispatch. The GPU writes the arguments right before it, so that the
 * driver has to wait for them with all that reads them. */
static void dispatch(const VkDispatchIndirectCommand *grid, int start)
{
    const struct arguments values = { *grid, 1 };
    const VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                      .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                      .dstAccessMask =
                                          VK_ACCESS_INDIRECT_COMMAND_READ_BIT |
                                          (start == PREDICATED
                                               ? VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT
                                               : 0) };
    const VkConditionalRenderingBeginInfoEXT condition = {
        .sType = VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT,
        .buffer = arguments,
        .offset = offsetof(struct arguments, condition)
    };

    if (start == DIRECT)
    {
        vkCmdDispatch(cmd, grid->x, grid->y, grid->z);
        return;
    }
    vkCmdUpdateBuffer(cmd, arguments, 0, sizeof(values), &values);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT |
                             (start == PREDICATED ? VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT
                                                  : 0),
                         0, 1, &barrier, 0, NULL, 0, NULL);
    if (start == INDIRECT)
    {
        vkCmdDispatchIndirect(cmd, arguments, offsetof(struct arguments, groups));
        return;
    }
    vkCmdBeginConditionalRenderingEXT(cmd, &condition);
    vkCmdDispatch(cmd, grid->x, grid->y, grid->z);
    vkCmdEndConditionalRenderingEXT(cmd);
}

static int run_round(int pipeline, uint32_t count, int start)
{
    /* A grid of three sides where the workgroups look at their numbers. */
    const VkDispatchIndirectCommand grid = pipeline == NUMBERS
                                               ? (VkDispatchIndirectCommand){ 4, 2, count / 8 }
                                               : (VkDispatchIndirectCommand){ count, 1, 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    const volatile struct state *state = maps[STATE];
    const uint32_t *visits = maps[VISITS];
    uint32_t i, wrong = 0;
    bool good;

    prepare(pipeline, count, &grid);
    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    clear_image();
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[pipeline]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    dispatch(&grid, start);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences"))
        return 2;

    if (is_tree(pipeline)) return check_tree(pipeline, count, start);
    if (pipeline == MEETING) return check_meeting(count, start);
    if (pipeline == MESSAGES) return check_messages(count);
    if (pipeline == LOCK || pipeline == TICKETS || pipeline == SHARED || pipeline == RESULT)
    {
        /* VISITS has the locks: the turn, the word and the tickets. TAKEN is the
         * sum of what the invocations of each workgroup counted, 1 to LOCAL_SIZE. */
        for (i = 0; i < count; i++) wrong += visits[3 * i + 1] != LOCAL_SIZE;
        good = !wrong && !state->gave_up &&
               state->taken == count * LOCAL_SIZE * (LOCAL_SIZE + 1) / 2;
        printf("vkcoherent: %s, %u groups: %s, at most %u turns, %u invocations gave up, "
               "%u words wrong\n",
               kinds[pipeline].name, count, good ? "ok" : "wrong", state->turns, state->gave_up,
               wrong);
        return good ? 0 : 1;
    }
    printf("vkcoherent: %s, %u groups: %s, at most %u turns, %u invocations gave up\n",
           kinds[pipeline].name, count, state->gave_up ? "wrong" : "ok", state->turns,
           state->gave_up);
    return state->gave_up ? 1 : 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkcoherent",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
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
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkcoherent: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkcoherent: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkcoherent: the loader has no %s\n", #name);                                       \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device(false) || !create_pipelines(false)) return 2;
    for (i = 0; i < sizeof(rounds) / sizeof(rounds[0]); i++)
    {
        uint32_t groups = rounds[i].groups;
        int result;

        if (is_robust(rounds[i].pipeline) && !pipelines[BUSY])
        {
            /* The first device is left, with its objects, to the end of the process. */
            if (!create_device(true) || !create_pipelines(true)) return 2;
        }
        if (groups & A_CORE) groups = (groups & ~A_CORE) * gpu_cores();
        if (!groups)
        {
            printf("vkcoherent: %s: left out, the system does not tell the GPU's cores\n",
                   kinds[rounds[i].pipeline].name);
            continue;
        }
        if (!pipelines[rounds[i].pipeline])
        {
            printf("vkcoherent: %s: left out, the device has no shaderInt64\n",
                   kinds[rounds[i].pipeline].name);
            continue;
        }
        if (rounds[i].pipeline == NUMBERS && groups > MAX_NUMBERS) groups = MAX_NUMBERS;
        result = run_round(rounds[i].pipeline, groups, rounds[i].start);
        if (result == 2) return 2;
        status |= result;
    }
    vkDestroyDevice(device, NULL);
    return status;
}
