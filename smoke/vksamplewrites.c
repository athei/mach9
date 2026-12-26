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
 *   counted per sample  a pipeline statistics query has to count each run once,
 *             with and without writes to memory (#636)
 *
 * Without the sample no pixel may have more than one run (#576). In all of them
 * at least MIN_RUNS runs have to come, so an empty draw fails. The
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
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vksamplewrites-atomic64-samples.frag.h"
#include "vksamplewrites-atomic64.frag.h"
#include "vksamplewrites-samples.frag.h"
#include "vksamplewrites-subgroups.frag.h"
#include "vksamplewrites.frag.h"
#include "vksamplewrites.vert.h"

#define SIDE 64u /* as in vksamplewrites.frag */
#define MIN_RUNS 1000u
#define WAIT_NS 3000000000ull
#define WATCHDOG_SECONDS 10

/* KIND of the shaders */
enum { STORE, COHERENT, DISCARD, DEMOTED, EXCHANGE, VIEW, RETRY, RETRY_BUFFER, QUIET, WAIT };

enum { PIXELS, SAMPLES, ATOMIC64, ATOMIC64_SAMPLES, SUBGROUPS, SHADERS };

static const struct
{
    const char *name;
    uint32_t shader, kind;
    VkSampleCountFlagBits samples;
    bool counted; /* by a query */
    bool robust;  /* storage buffers with robustBufferAccess2 */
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
    { "counted per sample", SUBGROUPS, 0, 4, true, false },
    { "counted per sample without writes", SAMPLES, QUIET, 4, true, false },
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
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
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
static bool create_image(struct image *image, VkSampleCountFlagBits samples, VkImageUsageFlags usage)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_R32_UINT,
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
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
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

static bool create_pipelines(void)
{
    const VkFormat format = VK_FORMAT_R32_UINT;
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
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO
    };
    VkPipelineColorBlendAttachmentState mask = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT };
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
    VkShaderModule shaders[SHADERS];

    if (!create_module(vksamplewrites_vert, sizeof(vksamplewrites_vert), &stages[0].module) ||
        !create_module(vksamplewrites_frag, sizeof(vksamplewrites_frag), &shaders[PIXELS]) ||
        !create_module(vksamplewrites_samples_frag, sizeof(vksamplewrites_samples_frag),
                       &shaders[SAMPLES]) ||
        !create_module(vksamplewrites_atomic64_frag, sizeof(vksamplewrites_atomic64_frag),
                       &shaders[ATOMIC64]) ||
        !create_module(vksamplewrites_atomic64_samples_frag,
                       sizeof(vksamplewrites_atomic64_samples_frag), &shaders[ATOMIC64_SAMPLES]) ||
        !create_module(vksamplewrites_subgroups_frag, sizeof(vksamplewrites_subgroups_frag),
                       &shaders[SUBGROUPS]))
        return false;
    stages[1].pSpecializationInfo = &constants;
    for (i = 0; i < CASES; i++)
    {
        kind = cases[i].kind;
        multisample.rasterizationSamples = cases[i].samples;
        stages[1].module = shaders[cases[i].shader];
        rendering.pNext = cases[i].robust ? &robustness : NULL;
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

static void barrier(VkImage image, VkImageLayout from, VkPipelineStageFlags before,
                    VkAccessFlags written, VkPipelineStageFlags after, VkAccessFlags used)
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
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };

    vkCmdPipelineBarrier(cmd, before, after, 0, 0, NULL, 0, NULL, 1, &info);
}

static bool draw(uint32_t i)
{
    const struct image *color_target = &targets[cases[i].samples];
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    /* Not 0, which an atomic that did not run might return. */
    const VkClearColorValue clear = { .uint32 = { 5 } };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = color_target->view,
                                        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { SIDE, SIDE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };

    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    barrier(texels.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    barrier(color_target->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    vkCmdClearColorImage(cmd, texels.image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
    barrier(texels.image, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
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

static int run_case(uint32_t n)
{
    static uint32_t sample_runs; /* at 4 samples */
    const uint32_t kind = cases[n].kind, shader = cases[n].shader;
    const bool per_pixel = shader == PIXELS || shader == ATOMIC64;
    const bool discards = shader == PIXELS && (kind == DISCARD || kind == DEMOTED);
    uint32_t i, runs = 0, twice = 0, discarded = 0;
    uint64_t count = 0;
    bool good;

    memset(state, 0, sizeof(*state));
    for (i = 0; i < SIDE * SIDE; i++) state->words[i] = 5; /* as the texels */
    if (!draw(n)) return 2;
    if (cases[n].counted && !ok(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(count), &count,
                                                      sizeof(count), VK_QUERY_RESULT_64_BIT),
                                "vkGetQueryPoolResults"))
        return 2;
    for (i = 0; i < SIDE * SIDE; i++)
    {
        runs += state->runs[i];
        twice += per_pixel && state->runs[i] > 1;
        discarded += discards && i % SIDE % 3 == 0 && state->runs[i];
    }
    if (shader == SAMPLES && kind == EXCHANGE) sample_runs = runs;
    if (kind == QUIET) runs = sample_runs; /* it cannot count its own */
    good = runs >= MIN_RUNS && !twice && !discarded && !state->old && !state->gave_up;
    if (shader == ATOMIC64 || shader == ATOMIC64_SAMPLES) good = counted(runs) && good;
    if (shader == SUBGROUPS) good = grouped(runs) && good;
    if (kind == RETRY || kind == RETRY_BUFFER || kind == WAIT)
    {
        printf("vksamplewrites:   %u runs beside a pixel with other samples\n", state->pairs);
        good = good && (state->pairs || cases[n].samples == 1);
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
        !create_image(&targets[1], VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[2], VK_SAMPLE_COUNT_2_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[4], VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&targets[8], VK_SAMPLE_COUNT_8_BIT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) ||
        !create_image(&texels, VK_SAMPLE_COUNT_1_BIT,
                      VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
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
