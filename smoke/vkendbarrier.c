/*
 * vkendbarrier <libvulkan.1.dylib>: check that a barrier with nothing after it
 * in its command buffer still holds back the command buffers behind it in the
 * submission. Metal's barriers belong to an encoder, so KosmicKrisp has to
 * start one for a barrier that no command follows.
 *
 * Every case records many small steps, each in a command buffer of its own,
 * and submits them at once. The render pass steps load a whole
 * D32_SFLOAT_S8_UINT image, clear one texel of their own and store it, so a
 * step that overlaps with another one loses that one's texel. The cases:
 *
 *   pass-end     a pass, then the fragment to fragment barrier
 *   pass-alone   the barrier in a command buffer of its own after each pass
 *   secondary    pass and barrier in a secondary command buffer
 *   event        a pass that sets an event of VK_KHR_maintenance9, and the wait
 *                for the event in a command buffer of its own
 *   suspended    one pass, suspended and resumed between the command buffers.
 *                KosmicKrisp has a path of its own for the barrier of such a
 *                pass, which never lost a texel: this case only guards it.
 *   compute      a dispatch, slow and fast in turn, that copies a block of a
 *                buffer to the next block, and the compute to compute barrier
 *                in a command buffer of its own
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case lost a write, 0 otherwise. Build it against the Vulkan headers
 * (-I) the loader was built with.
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

#include "vkendbarrier.comp.h"

#define SIZE 32
#define TEXELS (SIZE * SIZE)
#define BLOCKS 65
#define BLOCK_WORDS 4096
#define WORDS (BLOCKS * BLOCK_WORDS)
/* Keeps every other dispatch busy while the one behind it reads its block, if
 * that one does not wait. */
#define SPIN 60000
#define FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 8

#define ASPECTS (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)
#define ALL VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
#define ANY (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)
#define TESTS                                                                                      \
    (VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT)
#define DS_READ VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT
#define DS_WRITE VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
#define COMPUTE VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT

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
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateCommandPool)                                                                         \
    X(vkResetCommandPool)                                                                          \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateEvent)                                                                               \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdClearDepthStencilImage)                                                                 \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdExecuteCommands)                                                                        \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdSetEvent2)                                                                              \
    X(vkCmdWaitEvents2)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum step
{
    PASS_END,
    PASS_ALONE,
    SECONDARY,
    EVENT,
    SUSPENDED,
    COMPUTE_STEP,
};

static const struct
{
    const char *name;
    enum step step;
} cases[] = {
    { "pass-end", PASS_END },   { "pass-alone", PASS_ALONE }, { "secondary", SECONDARY },
    { "event", EVENT },         { "suspended", SUSPENDED },   { "compute", COMPUTE_STEP },
};

/* Two command buffers a step, one ahead of the steps and one behind them. */
#define MAX_PRIMARY (2 * TEXELS + 2)

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkCommandBuffer primary[MAX_PRIMARY], secondary[TEXELS];
static VkEvent events[TEXELS];
static VkFence fence;
static VkImage image;
static VkImageView view;
/* The depth of the image, read back. */
static VkBuffer texel_buffer;
static float *texel_map;
static VkBuffer block_buffer;
static uint32_t *block_map;
static VkPipelineLayout block_layout;
static VkPipeline block_pipeline;
static VkDescriptorSet block_set;

/* The primary command buffers the case has begun so far. */
static uint32_t primary_count;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkendbarrier: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkendbarrier: no result within the watchdog's limit\n";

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
        printf("vkendbarrier: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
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
    const char *extension = VK_KHR_MAINTENANCE_9_EXTENSION_NAME;
    VkPhysicalDeviceMaintenance9FeaturesKHR maintenance9 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR,
        .maintenance9 = VK_TRUE
    };
    VkPhysicalDeviceVulkan13Features features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &maintenance9,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = &extension };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkendbarrier: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkendbarrier: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkendbarrier: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_commands(void)
{
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = MAX_PRIMARY };
    VkEventCreateInfo event_info = { .sType = VK_STRUCTURE_TYPE_EVENT_CREATE_INFO,
                                     .flags = VK_EVENT_CREATE_DEVICE_ONLY_BIT };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    uint32_t i;

    if (!ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    info.commandPool = command_pool;
    if (!ok(vkAllocateCommandBuffers(device, &info, primary), "vkAllocateCommandBuffers"))
        return false;
    info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    info.commandBufferCount = TEXELS;
    if (!ok(vkAllocateCommandBuffers(device, &info, secondary), "vkAllocateCommandBuffers"))
        return false;
    for (i = 0; i < TEXELS; i++)
        if (!ok(vkCreateEvent(device, &event_info, NULL, &events[i]), "vkCreateEvent"))
            return false;
    return ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

static bool create_buffer(VkDeviceSize size, VkBuffer *buffer, void **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT };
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

/* The pipeline that copies blocks, and the set with their buffer. */
static bool create_block_pipeline(void)
{
    VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = sizeof(vkendbarrier_comp),
                                        .pCode = vkendbarrier_comp };
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType =
                                                 VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &size };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 4 * sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo layout_info = { .sType =
                                                   VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" }
    };
    VkDescriptorSetAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorSetCount = 1
    };
    VkDescriptorBufferInfo buffer = { block_buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer };
    VkDescriptorSetLayout set_layout;

    if (!ok(vkCreateShaderModule(device, &module, NULL, &info.stage.module),
            "vkCreateShaderModule") ||
        !ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &allocate_info.descriptorPool),
            "vkCreateDescriptorPool"))
        return false;
    layout_info.pSetLayouts = &set_layout;
    allocate_info.pSetLayouts = &set_layout;
    if (!ok(vkAllocateDescriptorSets(device, &allocate_info, &block_set),
            "vkAllocateDescriptorSets") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &block_layout),
            "vkCreatePipelineLayout"))
        return false;
    write.dstSet = block_set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    info.layout = block_layout;
    return ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &block_pipeline),
              "vkCreateComputePipelines");
}

static bool create_image(void)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = FORMAT,
                                        .subresourceRange = { ASPECTS, 0, 1, 0, 1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image, &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = image;
    return ok(vkCreateImageView(device, &view_info, NULL, &view), "vkCreateImageView");
}

static void barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 src, VkAccessFlags2 src_access,
                    VkPipelineStageFlags2 dst, VkAccessFlags2 dst_access)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = src,
                                .srcAccessMask = src_access,
                                .dstStageMask = dst,
                                .dstAccessMask = dst_access };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };

    vkCmdPipelineBarrier2(cmd, &info);
}

/* What the passes need between them. */
static void pass_barrier(VkCommandBuffer cmd)
{
    barrier(cmd, TESTS, DS_WRITE, TESTS, DS_READ | DS_WRITE);
}

static float depth_of(uint32_t texel)
{
    return (float)(1 + texel) / 4096;
}

/* A pass that clears <texel> and keeps the others. */
static void pass(VkCommandBuffer cmd, uint32_t texel, VkRenderingFlags flags)
{
    VkRect2D own = { { (int32_t)(texel % SIZE), (int32_t)(texel / SIZE) }, { 1, 1 } };
    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .flags = flags,
                             .renderArea = { .extent = { SIZE, SIZE } },
                             .layerCount = 1,
                             .pDepthAttachment = &attachment,
                             .pStencilAttachment = &attachment };
    VkClearAttachment clear = { .aspectMask = ASPECTS,
                                .clearValue = { .depthStencil = { depth_of(texel), 7 } } };
    VkClearRect rect = { own, 0, 1 };

    vkCmdBeginRendering(cmd, &info);
    vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
    vkCmdEndRendering(cmd);
}

static VkCommandBuffer begin_primary(void)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkCommandBuffer cmd = primary[primary_count++];

    return ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer") ? cmd : VK_NULL_HANDLE;
}

static bool end(VkCommandBuffer cmd)
{
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
}

/* Pass <i> and its barrier in a secondary command buffer that <cmd> executes. */
static bool execute_pass(VkCommandBuffer cmd, uint32_t i)
{
    VkCommandBufferInheritanceInfo inheritance = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                                       .pInheritanceInfo = &inheritance };

    if (!ok(vkBeginCommandBuffer(secondary[i], &begin), "vkBeginCommandBuffer")) return false;
    pass(secondary[i], i, 0);
    pass_barrier(secondary[i]);
    if (!end(secondary[i])) return false;
    vkCmdExecuteCommands(cmd, 1, &secondary[i]);
    return true;
}

/* Records step <i> into command buffers of its own. */
static bool record_step(enum step step, uint32_t i)
{
    VkMemoryBarrier2 set_memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                    .srcStageMask = TESTS };
    VkMemoryBarrier2 wait_memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                     .srcStageMask = TESTS,
                                     .srcAccessMask = DS_WRITE,
                                     .dstStageMask = TESTS,
                                     .dstAccessMask = DS_READ | DS_WRITE };
    VkDependencyInfo set = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .dependencyFlags = VK_DEPENDENCY_ASYMMETRIC_EVENT_BIT_KHR,
                             .memoryBarrierCount = 1,
                             .pMemoryBarriers = &set_memory };
    VkDependencyInfo wait = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .dependencyFlags = VK_DEPENDENCY_ASYMMETRIC_EVENT_BIT_KHR,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &wait_memory };
    /* The source, the destination, the rounds of the shader's loop and a zero */
    uint32_t blocks[4] = { i * BLOCK_WORDS, (i + 1) * BLOCK_WORDS, i % 2 ? 0 : SPIN, 0 };
    VkRenderingFlags flags = (i ? VK_RENDERING_RESUMING_BIT : 0) |
                             (i + 1 < TEXELS ? VK_RENDERING_SUSPENDING_BIT : 0);
    VkCommandBuffer cmd = begin_primary();

    if (!cmd) return false;
    switch (step)
    {
    case PASS_END:
        pass(cmd, i, 0);
        pass_barrier(cmd);
        break;
    case PASS_ALONE:
        pass(cmd, i, 0);
        if (!end(cmd) || !(cmd = begin_primary())) return false;
        pass_barrier(cmd);
        break;
    case SECONDARY:
        if (!execute_pass(cmd, i)) return false;
        break;
    case EVENT:
        pass(cmd, i, 0);
        vkCmdSetEvent2(cmd, events[i], &set);
        if (!end(cmd) || !(cmd = begin_primary())) return false;
        vkCmdWaitEvents2(cmd, 1, &events[i], &wait);
        break;
    case SUSPENDED:
        pass(cmd, i, flags);
        break;
    case COMPUTE_STEP:
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, block_pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, block_layout, 0, 1, &block_set,
                                0, NULL);
        vkCmdPushConstants(cmd, block_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(blocks),
                           blocks);
        vkCmdDispatch(cmd, BLOCK_WORDS / 64, 1, 1);
        if (!end(cmd) || !(cmd = begin_primary())) return false;
        barrier(cmd, COMPUTE, VK_ACCESS_2_SHADER_WRITE_BIT, COMPUTE,
                VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        break;
    }
    return end(cmd);
}

/* Clears the image to 0 ahead of the steps. */
static bool record_clear(void)
{
    VkImageMemoryBarrier2 to_general = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                         .srcStageMask = ALL,
                                         .srcAccessMask = ANY,
                                         .dstStageMask = ALL,
                                         .dstAccessMask = ANY,
                                         .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                         .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                         .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                         .image = image,
                                         .subresourceRange = { ASPECTS, 0, 1, 0, 1 } };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .imageMemoryBarrierCount = 1,
                              .pImageMemoryBarriers = &to_general };
    VkClearDepthStencilValue zero = { 0 };
    VkCommandBuffer cmd = begin_primary();

    if (!cmd) return false;
    vkCmdPipelineBarrier2(cmd, &info);
    vkCmdClearDepthStencilImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1,
                                &to_general.subresourceRange);
    barrier(cmd, ALL, ANY, ALL, ANY);
    return end(cmd);
}

/* Copies the depth of the image to its buffer. */
static bool record_readback(void)
{
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 },
                               .imageExtent = { SIZE, SIZE, 1 } };
    VkCommandBuffer cmd = begin_primary();

    if (!cmd) return false;
    barrier(cmd, ALL, ANY, ALL, ANY);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, texel_buffer, 1, &copy);
    barrier(cmd, ALL, ANY, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    return end(cmd);
}

static bool run_steps(enum step step)
{
    uint32_t steps = step == COMPUTE_STEP ? BLOCKS - 1 : TEXELS, i;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pCommandBuffers = primary };

    primary_count = 0;
    if (!ok(vkResetCommandPool(device, command_pool, 0), "vkResetCommandPool") || !record_clear())
        return false;
    for (i = 0; i < steps; i++)
        if (!record_step(step, i)) return false;
    if (!record_readback()) return false;
    submit.commandBufferCount = primary_count;
    return ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

/* Fills the buffers: no depth yet, and one block to copy along. */
static void fill(void)
{
    uint32_t i;

    for (i = 0; i < TEXELS; i++)
        texel_map[i] = -1;
    for (i = 0; i < WORDS; i++)
        block_map[i] = i < BLOCK_WORDS ? i + 1 : 0;
}

/* The texels, or the words, that a step's write did not end up in. */
static uint32_t count_lost(enum step step)
{
    uint32_t lost = 0, i;

    if (step == COMPUTE_STEP)
        for (i = 0; i < WORDS; i++)
            lost += block_map[i] != i % BLOCK_WORDS + 1;
    else
        for (i = 0; i < TEXELS; i++)
            lost += texel_map[i] != depth_of(i);
    return lost;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkendbarrier",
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
        printf("vkendbarrier: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkendbarrier: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkendbarrier: the loader has no %s\n", #name);                                     \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_commands() || !create_image() ||
        !create_buffer(TEXELS * sizeof(float), &texel_buffer, (void **)&texel_map) ||
        !create_buffer(WORDS * sizeof(uint32_t), &block_buffer, (void **)&block_map) ||
        !create_block_pipeline())
        return 2;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        uint32_t lost;

        fill();
        if (!run_steps(cases[i].step)) return 2;
        lost = count_lost(cases[i].step);
        if (!lost)
        {
            printf("vkendbarrier: %s: ok\n", cases[i].name);
            continue;
        }
        printf("vkendbarrier: %s: %u %s lost\n", cases[i].name, lost,
               cases[i].step == COMPUTE_STEP ? "words" : "texels");
        failed++;
    }
    if (failed)
        printf("vkendbarrier: FAIL, %d cases failed\n", failed);
    else
        printf("vkendbarrier: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
