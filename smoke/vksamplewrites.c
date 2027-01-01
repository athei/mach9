/*
 * vksamplewrites <libvulkan.1.dylib>: check what a fragment shader does to
 * memory on a target with 4 samples, or as many as a case names. Metal runs a
 * function that writes memory once for each covered sample, also if the shader
 * does not use the sample, and does a texture load ahead of all that if its
 * coordinate is the same for the samples. Direct3D runs such a shader once for
 * a pixel, which KosmicKrisp follows. Each case draws a triangle:
 *
 *   store     stores to its texel and loads it after a barrier: the load has to
 *             find the store (#570)
 *   coherent  the same with a coherent image (#523)
 *   discard   a third of the pixels are discarded before the write that counts
 *             the runs: they must have none (#592)
 *   demoted   each pixel adds to its texel with a load and a compare and
 *             exchange, until both found the same, also the pixels discarded
 *             before that, whose loops have to end too (#592)
 *   exchange  uses the sample, and 8x8 pixels add to one texel with a load and a
 *             compare and exchange, until both found the same: the loops have
 *             to end (#570)
 *   view      8x8 pixels, also once a sample, add to their texel and wait until
 *             they find that through a second, read-only binding of the image:
 *             the loops have to end (#624)
 *   view at 1 sample  the same on a target with one sample
 *   atomic64          each run adds 1 to one 64-bit word and tries to add 1 to
 *             another with a compare and exchange: the adds have to return
 *             0 to the number of runs - 1, once each, and the second word has to
 *             count the exchanges that found what they compared (#622)
 *   atomic64 per pixel  the same without the sample
 *   retry     each pixel adds to its texel as in demoted, also those that only
 *             help their neighbours in the run of a sample they do not cover:
 *             their loops have to end (#618)
 *   retry buffer  the same with a word of a buffer
 *   retry robust buffer  the same with robustBufferAccess2, whose loads are
 *             bounded
 *   retry per sample  the same with the sample
 *   wait per sample  each run, also those that only help their neighbours,
 *             repeats a compare and exchange as long as it finds the compared
 *             value, which the texel does not have or loses in the first turn:
 *             the loops have to end (#618)
 *   subgroups  the threads that subgroup operations count, once for each
 *             subgroup, have to be as many as the runs, and a vote must not have
 *             the threads without a run for the sample (#636)
 *   early subgroups, early subgroups behind depth  the same with forced early
 *             fragment tests: gl_HelperInvocation has to be true for the threads
 *             without a run (#713)
 *   counted per sample  a pipeline statistics query has to count each run once,
 *             with and without writes to memory (#636)
 *   counted   the same without the sample: a pixel once (#671)
 *   counted behind depth  the same with a depth test that some of the samples of
 *             a pixel fail: the pixel counts if one passes. Its FragCoord has the
 *             Centroid decoration, which Vulkan ignores: it has to be the center
 *             of the pixel (#672)
 *   counted without writes, counted with blending  the same for a shader that
 *             does not write memory, whose target KosmicKrisp reads in the
 *             shader for the blending
 *   counted with a full mask  the same with a sample mask that has all samples of
 *             the target
 *   counted with a sample mask  a pixel counts if one of its covered samples is in
 *             the mask
 *   counted per sample with one sample  the sample mask has one sample: the count is
 *             that of the pixels that cover it, which the case before finds
 *   counted per sample with the others  the rest of the runs without a mask
 *   per sample with one sample, per sample with the others  the same for the runs
 *             that write memory: a sample outside the mask has none
 *   wait per sample with one sample, subgroups with the others  the loops of wait
 *             per sample and the threads of subgroups with such a mask
 *   wait with one sample  the loops of wait per sample without the sample: a run
 *             for each pixel that covers the one in the mask
 *   outside the mask at 1 sample  the mask leaves out the target's only sample: no
 *             run writes memory, and the query counts none
 *   color with a mask, color with a mask and a discard  a sample keeps the color of
 *             the target if it has no run, because of the mask or a discard. The
 *             runs of the others store to their texel (#713).
 *   early color with a mask, early color with a mask and a discard  the same with
 *             forced early fragment tests
 *   early color with a mask and a coverage  the same samples get the color if the
 *             shader returns a coverage of all of them. It writes no memory.
 *   early color with a mask and a cull distance  the same runs if the vertex shader
 *             writes one, for which KosmicKrisp discards. The shader does not.
 *   early color outside the mask at 1 sample, early color outside the mask and a
 *             coverage at 1 sample  the mask leaves out the target's only sample: the
 *             target keeps its color, also if the shader writes no memory (#713)
 *   early color with its own mask, early color with its own mask and a discard  the
 *             same if the shader returns a coverage without one of the samples (#713)
 *   early color with writes outside its own mask  the same colors if the runs that the
 *             coverage leaves out count themselves and store too, and as many runs and
 *             stores as without a coverage, which is early color (#713)
 *   early color with its own mask per pixel  the same colors for a shader that runs
 *             once for a pixel. It writes no memory.
 *   position per sample, position per sample behind depth  FragCoord has x, y, z
 *             and 1 / w at the sample (#672), and the query counts all runs of a
 *             shader with forced early tests (#701)
 *   counted at sample rate, counted at sample rate behind depth  the same runs of a
 *             shader without writes, whose pipeline asks for a run per sample
 *
 * Without the sample no pixel may have more than one run (#576). In all but
 * those outside the mask at least MIN_RUNS runs have to come, so an empty draw fails. The
 * loops give up after a bounded number of turns, so a fault fails the check and
 * does not hang the GPU. The atomic64 cases have no loop, but KosmicKrisp does
 * their atomics under a lock: one that is never released ends at the wait for
 * the draw.
 *
 * Prints a line per case. Exits with 2 when a case cannot run (a missing
 * feature, a failed setup, submit or wait) or the watchdog fires, else with 1
 * when a case has a wrong result, 0 otherwise. Build it against the Vulkan
 * headers (-I) the loader was built with.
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

#include "vksamplewrites-atomic64-samples.frag.h"
#include "vksamplewrites-atomic64.frag.h"
#include "vksamplewrites-counted-writes.frag.h"
#include "vksamplewrites-counted.frag.h"
#include "vksamplewrites-culls.vert.h"
#include "vksamplewrites-masked-all.frag.h"
#include "vksamplewrites-masked-covers.frag.h"
#include "vksamplewrites-masked-early.frag.h"
#include "vksamplewrites-masked-own.frag.h"
#include "vksamplewrites-masked-pixels.frag.h"
#include "vksamplewrites-masked-plain.frag.h"
#include "vksamplewrites-masked.frag.h"
#include "vksamplewrites-position.frag.h"
#include "vksamplewrites-samples.frag.h"
#include "vksamplewrites-subgroups-early.frag.h"
#include "vksamplewrites-subgroups.frag.h"
#include "vksamplewrites-waits.frag.h"
#include "vksamplewrites.frag.h"
#include "vksamplewrites.vert.h"

#define SIDE 64u /* as in vksamplewrites.frag */
#define MIN_RUNS 900u
#define DEPTH 0.7f /* an eighth of the triangle is behind it */
#define ALL 0xfu   /* the sample masks at 4 samples */
#define SOME 0x6u
#define ONE 0x2u
#define WAIT_NS 3000000000ull
#define WATCHDOG_SECONDS 10

/* KIND of the shaders */
enum { STORE, COHERENT, DISCARD, DEMOTED, EXCHANGE, VIEW, RETRY, RETRY_BUFFER, QUIET, WAIT };

enum { PIXELS, SAMPLES, ATOMIC64, ATOMIC64_SAMPLES, SUBGROUPS, SUBGROUPS_EARLY, COUNTED, COUNTED_WRITES, POSITION, WAITS,
       MASKED, MASKED_EARLY, MASKED_PLAIN, MASKED_COVERS, MASKED_OWN, MASKED_PIXELS, MASKED_ALL,
       SHADERS };

static const struct
{
    const char *name;
    uint32_t shader, kind;
    VkSampleCountFlagBits samples;
    bool counted; /* by a query */
    bool robust;  /* storage buffers with robustBufferAccess2 */
    bool depth;   /* a depth test against DEPTH */
    bool blended;
    bool shaded;  /* sample shading */
    bool culls;   /* a cull distance */
    VkSampleMask mask; /* or 0 for no mask */
} cases[] = {
    { "store", PIXELS, STORE, 4, false, false },
    { "coherent", PIXELS, COHERENT, 4, false, false },
    { "discard", PIXELS, DISCARD, 4, false, false },
    { "demoted", PIXELS, DEMOTED, 4, false, false },
    { "exchange", SAMPLES, EXCHANGE, 4, false, false },
    { "view", SAMPLES, VIEW, 4, false, false },
    { "view at 1 sample", SAMPLES, VIEW, 1, false, false },
    { "atomic64", ATOMIC64_SAMPLES, 0, 4, false, false },
    { "atomic64 per pixel", ATOMIC64, 0, 4, false, false },
    { "retry at 1 sample", PIXELS, RETRY, 1, false, false },
    { "retry at 2 samples", PIXELS, RETRY, 2, false, false },
    { "retry", PIXELS, RETRY, 4, false, false },
    { "retry at 8 samples", PIXELS, RETRY, 8, false, false },
    { "retry buffer at 1 sample", PIXELS, RETRY_BUFFER, 1, false, false },
    { "retry buffer", PIXELS, RETRY_BUFFER, 4, false, false },
    { "retry robust buffer", PIXELS, RETRY_BUFFER, 4, false, .robust = true },
    { "retry per sample at 2 samples", SAMPLES, RETRY, 2, false, false },
    { "retry per sample", SAMPLES, RETRY, 4, false, false },
    { "retry per sample at 8 samples", SAMPLES, RETRY, 8, false, false },
    { "retry buffer per sample", SAMPLES, RETRY_BUFFER, 4, false, false },
    { "wait per sample", SAMPLES, WAIT, 4, false, false },
    { "subgroups at 1 sample", SUBGROUPS, 0, 1, false, false },
    { "subgroups at 2 samples", SUBGROUPS, 0, 2, false, false },
    { "subgroups", SUBGROUPS, 0, 4, false, false },
    { "subgroups at 8 samples", SUBGROUPS, 0, 8, false, false },
    { "early subgroups at 2 samples", SUBGROUPS_EARLY, 0, 2, false, false },
    { "early subgroups", SUBGROUPS_EARLY, 0, 4, false, false },
    { "early subgroups at 8 samples", SUBGROUPS_EARLY, 0, 8, false, false },
    { "early subgroups behind depth", SUBGROUPS_EARLY, 0, 4, false, .depth = true },
    { "counted per sample", SUBGROUPS, 0, 4, true, false },
    { "counted per sample without writes", SAMPLES, QUIET, 4, true, false },
    { "counted", PIXELS, STORE, 4, true, false },
    { "counted behind depth", COUNTED_WRITES, 0, 4, true, .depth = true },
    { "counted without writes", COUNTED, 0, 4, true, .depth = true },
    { "counted with blending", COUNTED, 0, 4, true, .depth = true, .blended = true },
    { "counted with a full mask", COUNTED, 0, 4, true, .depth = true, .mask = ALL },
    { "counted with a sample mask", PIXELS, STORE, 4, true, .mask = SOME },
    { "counted with one sample", PIXELS, STORE, 4, true, .mask = ONE },
    { "counted per sample with one sample", SAMPLES, QUIET, 4, true, .mask = ONE },
    { "counted per sample with the others", SAMPLES, QUIET, 4, true, .mask = ALL & ~ONE },
    { "per sample with one sample", SAMPLES, STORE, 4, false, .mask = ONE },
    { "per sample with the others", SAMPLES, STORE, 4, false, .mask = ALL & ~ONE },
    { "wait per sample with one sample", SAMPLES, WAIT, 4, false, .mask = ONE },
    { "subgroups with the others", SUBGROUPS, 0, 4, false, .mask = ALL & ~ONE },
    { "wait with one sample", WAITS, WAIT, 4, false, .mask = ONE },
    { "outside the mask at 1 sample", PIXELS, STORE, 1, true, .mask = ONE },
    { "color with a mask", MASKED, STORE, 4, false, .mask = ALL & ~ONE },
    { "color with a mask and a discard", MASKED, DISCARD, 4, false, .mask = ALL & ~ONE },
    { "early color with a mask", MASKED_EARLY, STORE, 4, false, .mask = ALL & ~ONE },
    { "early color with a mask and a cull distance", MASKED_PLAIN, STORE, 4, false, .culls = true,
      .mask = ALL & ~ONE },
    { "early color with a mask and a coverage", MASKED_COVERS, QUIET, 4, false, .mask = ALL & ~ONE },
    { "early color with a mask and a discard", MASKED_EARLY, DISCARD, 4, false, .mask = ALL & ~ONE },
    { "early color outside the mask at 1 sample", MASKED_EARLY, STORE, 1, false, .mask = ONE },
    { "early color outside the mask and a coverage at 1 sample", MASKED_COVERS, QUIET, 1, false,
      .mask = ONE },
    { "early color at 1 sample", MASKED_EARLY, STORE, 1, false, false },
    { "early color with its own mask at 1 sample", MASKED_OWN, STORE, 1, false, false },
    { "early color with its own mask per pixel at 1 sample", MASKED_PIXELS, QUIET, 1, false, false },
    { "early color with writes outside its own mask at 1 sample", MASKED_ALL, STORE, 1, false, false },
    { "early color with its own mask and a discard at 1 sample", MASKED_OWN, DISCARD, 1, false, false },
    { "early color", MASKED_EARLY, STORE, 4, false, false },
    { "early color with its own mask", MASKED_OWN, STORE, 4, false, false },
    { "early color with its own mask per pixel", MASKED_PIXELS, QUIET, 4, false, false },
    { "early color with writes outside its own mask", MASKED_ALL, STORE, 4, false, false },
    { "early color with its own mask and a discard", MASKED_OWN, DISCARD, 4, false, false },
    { "early color with both masks and a discard", MASKED_OWN, DISCARD, 4, false, .mask = ALL & ~ONE },
    { "position per sample", POSITION, 0, 4, true, false },
    { "position per sample behind depth", POSITION, 0, 4, true, .depth = true },
    { "counted at sample rate", COUNTED, 0, 4, true, .shaded = true },
    { "counted at sample rate behind depth", COUNTED, 0, 4, true, .depth = true, .shaded = true },
};
#define CASES (sizeof(cases) / sizeof(cases[0]))

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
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
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The State buffer of the shaders. */
struct state
{
    uint32_t old, gave_up, pairs, votes, runs[SIDE * SIDE], words[SIDE * SIDE];
    uint32_t threads[4];
    uint64_t added, swapped;
    uint32_t swaps, found[SIDE * SIDE * 4];
    /* Not of the shaders: the resolved color and the texels of the color cases */
    uint8_t color[SIDE * SIDE][4];
    uint32_t texels[SIDE * SIDE];
};

struct image
{
    VkImage image;
    VkImageView view;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static struct image targets[9], texels; /* a target by its samples */
static struct image color_target, depth_target; /* 4 samples */
static struct image resolved;                   /* of the color cases */
static VkBuffer buffer;
static struct state *state;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipelines[CASES];
static VkDescriptorSet set;
static VkCommandBuffer cmd;
static VkFence fence;
static VkQueryPool queries;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vksamplewrites: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vksamplewrites: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static bool create_device(void)
{
    static const char *const extension = VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME;
    float priority = 1.0f;
    VkPhysicalDeviceVulkan13Features has13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
    };
    VkPhysicalDeviceVulkan12Features has12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &has13
    };
    VkPhysicalDeviceFeatures2 has = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                      .pNext = &has12 };
    VkPhysicalDevicePipelineRobustnessFeaturesEXT use_robustness = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT,
        .pipelineRobustness = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features use13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &use_robustness,
        .shaderDemoteToHelperInvocation = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features use12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &use13,
        .shaderBufferInt64Atomics = VK_TRUE
    };
    VkPhysicalDeviceFeatures2 use = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                      .pNext = &use12,
                                      .features = { .sampleRateShading = VK_TRUE,
                                                    .shaderCullDistance = VK_TRUE,
                                                    .pipelineStatisticsQuery = VK_TRUE,
                                                    .shaderInt64 = VK_TRUE,
                                                    .fragmentStoresAndAtomics = VK_TRUE } };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &use,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vksamplewrites: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vksamplewrites: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures2(physical, &has);
    if (!has.features.sampleRateShading || !has.features.fragmentStoresAndAtomics ||
        !has.features.shaderCullDistance ||
        !has.features.pipelineStatisticsQuery ||
        !has.features.shaderInt64 || !has12.shaderBufferInt64Atomics ||
        !has13.shaderDemoteToHelperInvocation || !has13.dynamicRendering)
    {
        printf("vksamplewrites: a feature the draws need is missing\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (queue_family < count && !(families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        queue_family++;
    if (queue_family == count)
    {
        printf("vksamplewrites: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* The State buffer, mapped and left to the end of the process. */
static bool create_state(void)
{
    const VkMemoryPropertyFlags flags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(*state),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i = 0;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    while (i < types.memoryTypeCount && (!(req.memoryTypeBits & (1u << i)) ||
                                         (types.memoryTypes[i].propertyFlags & flags) != flags))
        i++;
    if (i == types.memoryTypeCount)
    {
        printf("vksamplewrites: no host-visible coherent memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&state), "vkMapMemory");
}

/* An image of SIDE by SIDE texels, left to the end of the process. */
static bool create_image(struct image *image, VkFormat format, VkSampleCountFlagBits samples,
                         VkImageUsageFlags usage)
{
    const VkImageAspectFlags aspect = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT
                                                                     : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { SIDE, SIDE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = samples,
                               .usage = usage };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = info.format,
        .subresourceRange = { aspect, 0, 1, 0, 1 }
    };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &image->image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image->image, &req);
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = (uint32_t)__builtin_ctz(req.memoryTypeBits);
    view_info.image = image->image;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindImageMemory(device, image->image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, &image->view), "vkCreateImageView");
}

/* The set with the image at its three bindings and the buffer. */
static bool create_set(void)
{
    const VkDescriptorType types[] = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                       VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                       VK_DESCRIPTOR_TYPE_STORAGE_IMAGE };
    const VkDescriptorImageInfo image_info = { .imageView = texels.view,
                                               .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    const VkDescriptorBufferInfo buffer_info = { buffer, 0, VK_WHOLE_SIZE };
    VkDescriptorSetLayoutBinding bindings[4];
    VkWriteDescriptorSet writes[4];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize pool_sizes[] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3 },
                                          { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = pool_sizes };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkDescriptorPool pool;
    uint32_t i;

    for (i = 0; i < 4; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, types[i], 1, VK_SHADER_STAGE_FRAGMENT_BIT,
                                                      NULL };
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    for (i = 0; i < 4; i++)
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstSet = set,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = types[i],
                                            .pImageInfo = &image_info,
                                            .pBufferInfo = &buffer_info };
    vkUpdateDescriptorSets(device, 4, writes, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* Whether case <i> reads back the color. */
static bool reads_color(uint32_t i)
{
    return cases[i].shader == MASKED || cases[i].shader == MASKED_EARLY ||
           cases[i].shader == MASKED_PLAIN || cases[i].shader == MASKED_COVERS ||
           cases[i].shader == MASKED_OWN || cases[i].shader == MASKED_PIXELS ||
           cases[i].shader == MASKED_ALL;
}

/* Whether the shader of case <i> writes a color, not a number. */
static bool has_color(uint32_t i)
{
    return cases[i].shader == COUNTED || cases[i].shader == COUNTED_WRITES ||
           cases[i].shader == POSITION || reads_color(i);
}

/* Creates the module of COUNTED_WRITES with FragCoord decorated Centroid, which
 * glslang does not take in GLSL. */
static bool create_centroid_module(VkShaderModule *module)
{
    enum { WORDS = sizeof(vksamplewrites_counted_writes_frag) / sizeof(uint32_t) };
    static const uint32_t decorate = 0x47; /* OpDecorate */
    static const uint32_t built_in = 11, frag_coord = 15, centroid = 16;
    uint32_t code[WORDS + 3], i, size = 0;

    for (i = 0; i < WORDS; i++)
    {
        const uint32_t *word = &vksamplewrites_counted_writes_frag[i];

        code[size++] = *word;
        if (size != i + 1 || i < 3 || word[-3] != (4u << 16 | decorate) || word[-1] != built_in ||
            word[0] != frag_coord)
            continue;
        code[size++] = 3u << 16 | decorate;
        code[size++] = word[-2];
        code[size++] = centroid;
    }
    if (size != WORDS + 3)
    {
        printf("vksamplewrites: the shader has no FragCoord to decorate\n");
        return false;
    }
    return create_module(code, sizeof(code), module);
}

static bool create_pipelines(void)
{
    VkFormat format;
    const VkViewport viewport = { 0.0f, 0.0f, SIDE, SIDE, 0.0f, 1.0f };
    const VkRect2D scissor = { { 0, 0 }, { SIDE, SIDE } };
    const VkSpecializationMapEntry constant = { .constantID = 0, .size = sizeof(uint32_t) };
    uint32_t i, kind;
    const VkSpecializationInfo constants = { .mapEntryCount = 1,
                                             .pMapEntries = &constant,
                                             .dataSize = sizeof(kind),
                                             .pData = &kind };
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" }
    };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .minSampleShading = 1.0f
    };
    const VkPipelineDepthStencilStateCreateInfo depth = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = VK_TRUE,
        .depthCompareOp = VK_COMPARE_OP_LESS
    };
    VkPipelineColorBlendAttachmentState mask = { .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                 .dstColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                 .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                 .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &mask
    };
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .colorAttachmentCount = 1,
                                                .pColorAttachmentFormats = &format };
    const VkPipelineRobustnessCreateInfoEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT,
        .storageBuffers = VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_ROBUST_BUFFER_ACCESS_2_EXT
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewports,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pColorBlendState = &blend,
                                          .layout = pipeline_layout };
    VkShaderModule shaders[SHADERS], vertex[2]; /* the second with a cull distance */

    if (!create_module(vksamplewrites_vert, sizeof(vksamplewrites_vert), &vertex[0]) ||
        !create_module(vksamplewrites_culls_vert, sizeof(vksamplewrites_culls_vert), &vertex[1]) ||
        !create_module(vksamplewrites_frag, sizeof(vksamplewrites_frag), &shaders[PIXELS]) ||
        !create_module(vksamplewrites_samples_frag, sizeof(vksamplewrites_samples_frag),
                       &shaders[SAMPLES]) ||
        !create_module(vksamplewrites_atomic64_frag, sizeof(vksamplewrites_atomic64_frag),
                       &shaders[ATOMIC64]) ||
        !create_module(vksamplewrites_atomic64_samples_frag,
                       sizeof(vksamplewrites_atomic64_samples_frag), &shaders[ATOMIC64_SAMPLES]) ||
        !create_module(vksamplewrites_subgroups_frag, sizeof(vksamplewrites_subgroups_frag),
                       &shaders[SUBGROUPS]) ||
        !create_module(vksamplewrites_subgroups_early_frag,
                       sizeof(vksamplewrites_subgroups_early_frag), &shaders[SUBGROUPS_EARLY]) ||
        !create_module(vksamplewrites_counted_frag, sizeof(vksamplewrites_counted_frag),
                       &shaders[COUNTED]) ||
        !create_module(vksamplewrites_position_frag, sizeof(vksamplewrites_position_frag),
                       &shaders[POSITION]) ||
        !create_module(vksamplewrites_waits_frag, sizeof(vksamplewrites_waits_frag), &shaders[WAITS]) ||
        !create_module(vksamplewrites_masked_frag, sizeof(vksamplewrites_masked_frag),
                       &shaders[MASKED]) ||
        !create_module(vksamplewrites_masked_early_frag, sizeof(vksamplewrites_masked_early_frag),
                       &shaders[MASKED_EARLY]) ||
        !create_module(vksamplewrites_masked_plain_frag, sizeof(vksamplewrites_masked_plain_frag),
                       &shaders[MASKED_PLAIN]) ||
        !create_module(vksamplewrites_masked_covers_frag, sizeof(vksamplewrites_masked_covers_frag),
                       &shaders[MASKED_COVERS]) ||
        !create_module(vksamplewrites_masked_own_frag, sizeof(vksamplewrites_masked_own_frag),
                       &shaders[MASKED_OWN]) ||
        !create_module(vksamplewrites_masked_pixels_frag, sizeof(vksamplewrites_masked_pixels_frag),
                       &shaders[MASKED_PIXELS]) ||
        !create_module(vksamplewrites_masked_all_frag, sizeof(vksamplewrites_masked_all_frag),
                       &shaders[MASKED_ALL]) ||
        !create_centroid_module(&shaders[COUNTED_WRITES]))
        return false;
    stages[1].pSpecializationInfo = &constants;
    for (i = 0; i < CASES; i++)
    {
        kind = cases[i].kind;
        multisample.rasterizationSamples = cases[i].samples;
        multisample.pSampleMask = cases[i].mask ? &cases[i].mask : NULL;
        multisample.sampleShadingEnable = cases[i].shaded;
        stages[0].module = vertex[cases[i].culls];
        stages[1].module = shaders[cases[i].shader];
        rendering.pNext = cases[i].robust ? &robustness : NULL;
        rendering.depthAttachmentFormat = cases[i].depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;
        info.pDepthStencilState = cases[i].depth ? &depth : NULL;
        format = has_color(i) ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R32_UINT;
        mask.colorWriteMask = has_color(i) ? 0xf : VK_COLOR_COMPONENT_R_BIT;
        mask.blendEnable = cases[i].blended;
        if (!ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipelines[i]),
                "vkCreateGraphicsPipelines"))
            return false;
    }
    return true;
}

static bool create_commands(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = 1,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT
    };
    VkCommandPool pool;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

static void barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                    VkPipelineStageFlags before, VkAccessFlags written, VkPipelineStageFlags after,
                    VkAccessFlags used)
{
    const VkImageMemoryBarrier info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = written,
        .dstAccessMask = used,
        .oldLayout = from,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { aspect, 0, 1, 0, 1 }
    };

    vkCmdPipelineBarrier(cmd, before, after, 0, 0, NULL, 0, NULL, 1, &info);
}

/* Copies the resolved color and the texels to the State buffer. */
static void read_color(void)
{
    VkBufferImageCopy copy = { .bufferOffset = offsetof(struct state, color),
                               .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                               .imageExtent = { SIDE, SIDE, 1 } };

    barrier(resolved.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    barrier(texels.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyImageToBuffer(cmd, resolved.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    copy.bufferOffset = offsetof(struct state, texels);
    vkCmdCopyImageToBuffer(cmd, texels.image, VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
}

static bool draw(uint32_t i)
{
    const struct image *target = !has_color(i) ? &targets[cases[i].samples]
                                 : cases[i].samples == 1 ? &resolved : &color_target;
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    /* Not 0, which an atomic that did not run might return. */
    const VkClearColorValue clear = { .uint32 = { 5 } };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = target->view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingAttachmentInfo depth = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = depth_target.view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                        .clearValue = { .depthStencil = { DEPTH, 0 } } };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color,
                                  .pDepthAttachment = cases[i].depth ? &depth : NULL };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };

    if (reads_color(i))
    {
        if (cases[i].samples > 1) color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
        color.resolveImageView = resolved.view;
        color.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
        color.clearValue.color.float32[1] = 1.0f; /* green, as in vksamplewrites-masked.frag */
    }
    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    if (reads_color(i))
        barrier(resolved.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    barrier(texels.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
    barrier(target->image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    if (cases[i].depth)
        barrier(depth_target.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                    VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    vkCmdClearColorImage(cmd, texels.image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    barrier(texels.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdResetQueryPool(cmd, queries, 0, 1);
    if (cases[i].counted) vkCmdBeginQuery(cmd, queries, 0, 0);
    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[i]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    if (cases[i].counted) vkCmdEndQuery(cmd, queries, 0);
    if (reads_color(i)) read_color();
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences");
}

/* Whether the runs counted up both 64-bit words one after another. */
static bool counted(uint32_t runs)
{
    uint32_t i, wrong = 0;

    for (i = 0; i < SIDE * SIDE * 4; i++) wrong += state->found[i] != (i < runs);
    printf("vksamplewrites:   added %llu, %u values not returned once, swapped %llu with %u exchanges\n",
           (unsigned long long)state->added, wrong, (unsigned long long)state->swapped, state->swaps);
    return state->added == runs && !wrong && state->swaps && state->swapped == state->swaps;
}

/* Whether each subgroup operation had the threads of the runs. */
static bool grouped(uint32_t runs)
{
    const uint32_t *threads = state->threads;

    printf("vksamplewrites:   threads in the sums %u, ballots %u, scans %u of %u subgroups, %u wrong "
           "votes\n", threads[0], threads[1], threads[2], threads[3], state->votes);
    return threads[0] == runs && threads[1] == runs && threads[2] == runs && !state->votes;
}

/* Whether as many samples of <count> have the color as <red> has for the pixel and,
 * with <stored>, each run stored to its texel, and nothing else did. */
static bool colored(uint32_t count, bool stored, const uint32_t *red)
{
    uint32_t i, more = 0, less = 0, lost = 0, stores = 0;

    for (i = 0; i < SIDE * SIDE; i++)
    {
        const uint32_t samples = (state->color[i][0] * count + 127) / 255; /* that are red */

        more += samples > red[i];
        less += samples < red[i];
        lost += state->color[i][1] != 255;
        stores += state->texels[i] != (stored && state->runs[i] ? 1 : 5); /* 5 is the clear */
    }
    printf("vksamplewrites:   %u pixels with the color of more samples than runs, %u of less, "
           "%u without the clear's, %u with a wrong texel\n", more, less, lost, stores);
    return !more && !less && !lost && !stores;
}

static int run_case(uint32_t n)
{
    static uint32_t sample_runs; /* at 4 samples */
    static uint32_t one_runs;    /* of the pixels that cover the sample of ONE */
    static uint32_t depth_runs;  /* of the pixels that DEPTH does not hide whole */
    static uint32_t rate_runs;   /* of the last case with POSITION */
    static uint32_t left_runs;   /* of the last color case, in the pixels the next one leaves */
    static uint32_t color_runs[SIDE * SIDE]; /* of the last color case that counts them */
    static uint32_t all_runs[SIDE * SIDE];   /* of the last color case without a mask */
    static uint32_t own_runs[SIDE * SIDE];   /* of the last with its own mask and no discard */
    const uint32_t kind = cases[n].kind, shader = cases[n].shader;
    const bool per_pixel = shader == PIXELS || shader == ATOMIC64 || shader == COUNTED_WRITES ||
                           shader == WAITS;
    const bool outside = cases[n].samples == 1 && cases[n].mask == ONE;
    const bool masked = (shader == SAMPLES || shader == SUBGROUPS || shader == WAITS ||
                         (reads_color(n) && shader != MASKED_OWN)) &&
                        cases[n].mask && !outside;
    const bool discards = (shader == PIXELS || reads_color(n)) && (kind == DISCARD || kind == DEMOTED);
    uint32_t i, runs = 0, twice = 0, discarded = 0, in_mask;
    uint64_t count = 0;
    bool good;

    memset(state, 0, sizeof(*state));
    for (i = 0; i < SIDE * SIDE; i++) state->words[i] = 5; /* as the texels */
    if (!draw(n)) return 2;
    if (cases[n].counted && !ok(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(count), &count,
                                                      sizeof(count), VK_QUERY_RESULT_64_BIT),
                                "vkGetQueryPoolResults"))
        return 2;
    if (reads_color(n) && kind == QUIET) /* it cannot count its own */
        memcpy(state->runs, color_runs, sizeof(color_runs));
    else if (reads_color(n))
        memcpy(color_runs, state->runs, sizeof(color_runs));
    for (i = 0; i < SIDE * SIDE; i++)
    {
        runs += state->runs[i];
        twice += per_pixel && state->runs[i] > 1;
        discarded += discards && i % SIDE % 3 == 0 && state->runs[i];
    }
    if (shader == SAMPLES && kind == EXCHANGE) sample_runs = runs;
    if (shader == COUNTED_WRITES) depth_runs = runs;
    if (shader == PIXELS && cases[n].mask == ONE && !outside) one_runs = runs;
    in_mask = cases[n].mask == ONE ? one_runs : sample_runs - one_runs;
    if (reads_color(n) && discards) in_mask = left_runs;
    if (reads_color(n))
        for (i = left_runs = 0; i < SIDE * SIDE; i++) left_runs += i % SIDE % 3 ? state->runs[i] : 0;
    if (kind == QUIET && shader != MASKED_PIXELS && !outside) /* it cannot count its own */
        runs = masked ? in_mask : sample_runs;
    if (shader == POSITION) rate_runs = runs;
    if (shader == COUNTED) runs = !cases[n].shaded ? depth_runs : cases[n].depth ? rate_runs : sample_runs;
    good = (outside ? !runs : runs >= MIN_RUNS) && !twice && !discarded && !state->old && !state->gave_up;
    if (shader == ATOMIC64 || shader == ATOMIC64_SAMPLES) good = counted(runs) && good;
    if (shader == SUBGROUPS || shader == SUBGROUPS_EARLY) good = grouped(runs) && good;
    if (reads_color(n))
        good = colored(cases[n].samples, kind != QUIET, shader == MASKED_ALL ? own_runs : state->runs) &&
               good;
    if (shader == MASKED_EARLY && !cases[n].mask) memcpy(all_runs, state->runs, sizeof(all_runs));
    if (shader == MASKED_OWN && kind == STORE) memcpy(own_runs, state->runs, sizeof(own_runs));
    if (shader == MASKED_ALL)
    {
        uint32_t lost = 0, left_out = 0;

        for (i = 0; i < SIDE * SIDE; i++)
        {
            lost += state->runs[i] != all_runs[i];
            left_out += all_runs[i] - own_runs[i];
        }
        printf("vksamplewrites:   %u runs outside the coverage, %u pixels without all their runs\n",
               left_out, lost);
        good = good && left_out && !lost;
    }
    if (masked && runs != in_mask)
    {
        printf("vksamplewrites:   %u runs, not the %u of the samples in the mask\n", runs, in_mask);
        good = false;
    }
    if (kind == RETRY || kind == RETRY_BUFFER || kind == WAIT)
    {
        printf("vksamplewrites:   %u runs beside a pixel with other samples\n", state->pairs);
        good = good && (state->pairs || cases[n].samples == 1);
    }
    if (shader == COUNTED_WRITES || shader == POSITION)
    {
        printf("vksamplewrites:   %u positions are not the %s\n", state->pairs,
               shader == POSITION ? "ones of their sample" : "center of their pixel");
        good = good && !state->pairs;
    }
    if (cases[n].counted)
    {
        printf("vksamplewrites:   the query counts %llu runs\n", (unsigned long long)count);
        good = good && count == runs;
    }
    printf("vksamplewrites: %s: %s, %u runs, %u pixels with more than one, %u discarded pixels with "
           "one, %u old values, %u loops gave up\n",
           cases[n].name, good ? "ok" : "wrong", runs, twice, discarded, state->old, state->gave_up);
    return good ? 0 : 1;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vksamplewrites",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int status = 0;
    uint32_t i;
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
        printf("vksamplewrites: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vksamplewrites: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vksamplewrites: the loader has no %s\n", #name);                                   \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_state() ||
        !create_image(&targets[1], VK_FORMAT_R32_UINT, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[2], VK_FORMAT_R32_UINT, 2, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[4], VK_FORMAT_R32_UINT, 4, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[8], VK_FORMAT_R32_UINT, 8, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&color_target, VK_FORMAT_R8G8B8A8_UNORM, 4,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&resolved, VK_FORMAT_R8G8B8A8_UNORM, 1,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT) ||
        !create_image(&depth_target, VK_FORMAT_D32_SFLOAT, 4,
                      VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) ||
        !create_image(&texels, VK_FORMAT_R32_UINT, 1,
                      VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !create_set() || !create_pipelines() || !create_commands())
        return 2;
    for (i = 0; i < CASES; i++)
    {
        int result = run_case(i);

        if (result == 2) return 2;
        status |= result;
    }
    vkDestroyDevice(device, NULL);
    return status;
}
