/*
 * vkscratch <libvulkan.1.dylib> dispatch|draw: check that a shader whose
 * bounded loops compare against a never-written element of a private array
 * ends (#370). Each case runs in a process of its own:
 *
 *   dispatch  vkscratch.comp, the shader of mesa#16923 as a compute shader,
 *             one invocation, which writes red into its buffer.
 *   draw      vkscratch.frag, the fragment shader of mesa#16923, on a
 *             256x256 B8G8R8A8 target cleared to black, which every pixel
 *             has to read back red.
 *
 * The loops of both shaders are bounded, so they end for any value of the
 * element. KosmicKrisp puts private arrays into an MSL array; read
 * uninitialized, that is undefined behavior in MSL, and the Metal compiler
 * of macOS 27.0.1 on an M4 Max dropped the exits of the fragment shader's
 * loops. KosmicKrisp zero-initializes the array to keep it defined. On
 * macOS 27.3 with an M5 Max both cases also end without the initialization,
 * so check_vkscratch_host in bundle-wine.sh also reads the MSL KosmicKrisp
 * prints under MESA_KK_DEBUG=msl for the initializer.
 *
 * The work takes well under a second; the wait for it gives up after 5 s,
 * and a watchdog ends the program after 7 s. Work that does not end runs
 * until the process exits, and vkDestroyDevice would wait for it, so the
 * program always ends with _exit, without vkDestroyDevice or destructors.
 *
 * Prints one result line. Exits with 2 when it cannot run (a failed setup or
 * submit) or its watchdog fires, else with 1 when the wait timed out or the
 * device was lost, 3 when the work ended with another color than red, 0
 * otherwise. Build it against the Vulkan headers (-I) the loader was built
 * with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vkscratch.comp.h"
#include "vkscratch.frag.h"
#include "vkscratch.vert.h"

#define WAIT_NS 5000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 7
#define SIZE 256
/* Red in B8G8R8A8, read as a little-endian word. */
#define RED_TEXEL 0xffff0000u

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
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateRenderPass)                                                                          \
    X(vkCreateFramebuffer)                                                                         \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdBeginRenderPass)                                                                        \
    X(vkCmdEndRenderPass)                                                                          \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The buffer of vkscratch.comp; vkscratch.frag reads params only. */
struct data
{
    float params[4], color[4];
};

static const struct data init = { { 5.0f, 3.0f, 0.6f, 0.0f }, { 0.0f, 0.0f, 0.0f, 0.0f } };

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkscratch: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkscratch: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static double seconds_since(const struct timespec *t0)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)(now.tv_sec - t0->tv_sec) + (double)(now.tv_nsec - t0->tv_nsec) / 1e9;
}

/* Picks the first device and a queue family with graphics and compute, and
 * creates the device. */
static bool create_device(void)
{
    const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkscratch: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkscratch: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & want) == want) break;
    if (i == count)
    {
        printf("vkscratch: no queue family with graphics and compute\n");
        return false;
    }
    queue_family = i;
    queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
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

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags,
                     VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = req->size };
    int type = find_memory_type(req->memoryTypeBits, flags);

    if (type < 0)
    {
        printf("vkscratch: no memory type with flags %#x in %#x\n", flags, req->memoryTypeBits);
        return false;
    }
    alloc.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &alloc, NULL, memory), "vkAllocateMemory");
}

/* A host-visible, coherent buffer of <size> bytes, mapped at *map. */
static bool create_host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer,
                               void **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

/* A pipeline layout with one set that binds <buffer> as a descriptor of
 * <type> at binding 0, and that set. */
static bool create_set(VkDescriptorType type, VkShaderStageFlags stage, VkBuffer buffer,
                       VkPipelineLayout *layout, VkDescriptorSet *set)
{
    VkDescriptorSetLayoutBinding binding = { 0, type, 1, stage, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1 };
    VkDescriptorPoolSize pool_size = { type, 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1 };
    VkDescriptorBufferInfo buffer_desc = { buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstBinding = 0,
                                   .descriptorCount = 1,
                                   .descriptorType = type,
                                   .pBufferInfo = &buffer_desc };
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout"))
        return false;
    layout_info.pSetLayouts = &set_layout;
    set_alloc.pSetLayouts = &set_layout;
    if (!ok(vkCreatePipelineLayout(device, &layout_info, NULL, layout), "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, set), "vkAllocateDescriptorSets"))
        return false;
    write.dstSet = *set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool begin_commands(VkCommandBuffer *cmd)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkCommandPool pool;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool")) return false;
    cmd_info.commandPool = pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, cmd), "vkAllocateCommandBuffers") &&
           ok(vkBeginCommandBuffer(*cmd, &begin), "vkBeginCommandBuffer");
}

/* Ends and submits <cmd> and waits for it. Returns 0 when it completed, 1
 * when the wait timed out or the device was lost, 2 on another error. */
static int submit_and_wait(VkCommandBuffer cmd, const char *what)
{
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    struct timespec start;
    VkFence fence;
    VkResult res;
    double at;

    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence"))
        return 2;
    clock_gettime(CLOCK_MONOTONIC, &start);
    if (!ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit")) return 2;
    res = vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS);
    at = seconds_since(&start);
    if (res == VK_TIMEOUT || res == VK_ERROR_DEVICE_LOST)
    {
        printf("vkscratch: %s: the work did not end: the wait returned %d at %.2f s\n", what,
               (int)res, at);
        return 1;
    }
    if (!ok(res, "vkWaitForFences")) return 2;
    printf("vkscratch: %s: the work ended after %.2f s\n", what, at);
    return 0;
}

static int run_dispatch(void)
{
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    volatile struct data *data;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    VkPipeline pipeline;
    VkCommandBuffer cmd;
    VkBuffer buffer;
    void *map;
    int status;

    if (!create_host_buffer(sizeof(struct data), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &buffer, &map) ||
        !create_set(VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT, buffer, &layout,
                    &set) ||
        !create_module(vkscratch_comp, sizeof(vkscratch_comp), &pipeline_info.stage.module))
        return 2;
    memcpy(map, &init, sizeof(init));
    data = map;
    pipeline_info.layout = layout;
    if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline),
            "vkCreateComputePipelines") ||
        !begin_commands(&cmd))
        return 2;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &to_host, 0, NULL, 0, NULL);
    if ((status = submit_and_wait(cmd, "dispatch"))) return status;
    printf("vkscratch: dispatch: color %g %g %g %g\n", data->color[0], data->color[1],
           data->color[2], data->color[3]);
    if (data->color[0] != 1.0f || data->color[1] != 0.0f || data->color[2] != 0.0f ||
        data->color[3] != 1.0f)
        return 3;
    return 0;
}

static int run_draw(void)
{
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = VK_FORMAT_B8G8R8A8_UNORM,
                                     .extent = { SIZE, SIZE, 1 },
                                     .mipLevels = 1,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .tiling = VK_IMAGE_TILING_OPTIMAL,
                                     .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                     .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                     .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_B8G8R8A8_UNORM,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkAttachmentDescription attachment = { .format = VK_FORMAT_B8G8R8A8_UNORM,
                                           .samples = VK_SAMPLE_COUNT_1_BIT,
                                           .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                           .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                           .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                           .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                           .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                           .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL };
    VkAttachmentReference color_ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkSubpassDescription subpass = { .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
                                     .colorAttachmentCount = 1,
                                     .pColorAttachments = &color_ref };
    VkSubpassDependency dependency = { .srcSubpass = 0,
                                       .dstSubpass = VK_SUBPASS_EXTERNAL,
                                       .srcStageMask =
                                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                       .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    VkRenderPassCreateInfo pass_info = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
                                         .attachmentCount = 1,
                                         .pAttachments = &attachment,
                                         .subpassCount = 1,
                                         .pSubpasses = &subpass,
                                         .dependencyCount = 1,
                                         .pDependencies = &dependency };
    VkFramebufferCreateInfo fb_info = { .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                        .attachmentCount = 1,
                                        .width = SIZE,
                                        .height = SIZE,
                                        .layers = 1 };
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
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport viewport = { 0.0f, 0.0f, SIZE, SIZE, 0.0f, 1.0f };
    VkRect2D scissor = { { 0, 0 }, { SIZE, SIZE } };
    VkPipelineViewportStateCreateInfo viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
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
    VkPipelineColorBlendAttachmentState blend_attachment = {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT
    };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment
    };
    VkGraphicsPipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport_state,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend
    };
    VkClearValue clear = { .color = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } } };
    VkRenderPassBeginInfo pass_begin = { .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                         .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                                         .clearValueCount = 1,
                                         .pClearValues = &clear };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { SIZE, SIZE, 1 } };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    const volatile uint32_t *texels;
    VkMemoryRequirements req;
    VkDeviceMemory image_memory;
    VkPipelineLayout layout;
    VkDescriptorSet set;
    VkPipeline pipeline;
    VkRenderPass pass;
    VkFramebuffer framebuffer;
    VkImageView view;
    VkImage image;
    VkCommandBuffer cmd;
    VkBuffer params, readback;
    void *params_map, *readback_map;
    uint32_t i, wrong = 0, first = 0;
    int status;

    if (!create_host_buffer(sizeof(init.params), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &params,
                            &params_map) ||
        !create_host_buffer(SIZE * SIZE * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &readback,
                            &readback_map) ||
        !create_set(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_SHADER_STAGE_FRAGMENT_BIT, params,
                    &layout, &set) ||
        !create_module(vkscratch_vert, sizeof(vkscratch_vert), &stages[0].module) ||
        !create_module(vkscratch_frag, sizeof(vkscratch_frag), &stages[1].module))
        return 2;
    memcpy(params_map, init.params, sizeof(init.params));
    memset(readback_map, 0, SIZE * SIZE * 4);
    texels = readback_map;

    if (!ok(vkCreateImage(device, &image_info, NULL, &image), "vkCreateImage")) return 2;
    vkGetImageMemoryRequirements(device, image, &req);
    if (!allocate(&req, 0, &image_memory) ||
        !ok(vkBindImageMemory(device, image, image_memory, 0), "vkBindImageMemory"))
        return 2;
    view_info.image = image;
    if (!ok(vkCreateImageView(device, &view_info, NULL, &view), "vkCreateImageView") ||
        !ok(vkCreateRenderPass(device, &pass_info, NULL, &pass), "vkCreateRenderPass"))
        return 2;
    fb_info.renderPass = pass;
    fb_info.pAttachments = &view;
    if (!ok(vkCreateFramebuffer(device, &fb_info, NULL, &framebuffer), "vkCreateFramebuffer"))
        return 2;
    pipeline_info.layout = layout;
    pipeline_info.renderPass = pass;
    if (!ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline),
            "vkCreateGraphicsPipelines") ||
        !begin_commands(&cmd))
        return 2;
    pass_begin.renderPass = pass;
    pass_begin.framebuffer = framebuffer;
    vkCmdBeginRenderPass(cmd, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &to_host, 0, NULL, 0, NULL);
    if ((status = submit_and_wait(cmd, "draw"))) return status;
    for (i = 0; i < SIZE * SIZE; i++)
        if (texels[i] != RED_TEXEL && !wrong++) first = i;
    if (wrong)
    {
        printf("vkscratch: draw: %u of %u pixels are not red, the first at %u,%u is %#010x\n",
               wrong, SIZE * SIZE, first % SIZE, first / SIZE, texels[first]);
        return 3;
    }
    printf("vkscratch: draw: all %u pixels are red\n", SIZE * SIZE);
    return 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkscratch",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    bool draw;
    void *loader;
    int status;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 3 || (strcmp(argv[2], "dispatch") && strcmp(argv[2], "draw")))
    {
        printf("usage: %s <libvulkan.1.dylib> dispatch|draw\n", argv[0]);
        return 2;
    }
    draw = !strcmp(argv[2], "draw");
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkscratch: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkscratch: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkscratch: the loader has no %s\n", #name);                                        \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device())
        status = 2;
    else
        status = draw ? run_draw() : run_dispatch();
    fflush(stdout);
    _exit(status);
}
