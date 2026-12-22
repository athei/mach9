/*
 * vkupdate <libvulkan.1.dylib>: check that a barrier from the COPY stage
 * makes a compute dispatch wait for a vkCmdUpdateBuffer before it (#392).
 * Vulkan has the command in the CLEAR stage, but vkd3d-proton
 * synchronizes it as COPY. KosmicKrisp ran it as a compute dispatch
 * and COPY as Metal's blit stage only, so the two dispatches ran in any
 * order. vkd3d-proton's shader that gathers occlusion query results then
 * followed a linked list that was not written yet, and never ended.
 *
 * Each of 5000 submits begins and ends 8 occlusion queries in a render
 * pass, copies their results into a buffer, updates the lists there and
 * walks them with vkupdate.comp, as vkd3d-proton does. The lists are zero
 * before each submit, so a walk that takes a step read one from before the
 * update. The step counts and sums are ~0 before it, which tells a dispatch
 * that wrote nothing from a good one. Four processes do so at once: a
 * dispatch gets ahead of the update more often with other work on the GPU.
 *
 * Prints a result line per process. Exits with 2 when one cannot run (a
 * missing feature, a failed setup or submit), a dispatch wrote no result or
 * a wrong sum, or a watchdog fires, else with 1 when a dispatch read a list
 * from before the update, 0 otherwise. Build it against the Vulkan headers
 * (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "vkupdate.comp.h"

#define SUBMITS 5000
#define QUERIES 8 /* the array sizes of vkupdate.comp */
#define WIDTH 640
#define HEIGHT 480
#define PROCESSES 4
#define WAIT_NS 5000000000ull
#define WATCHDOG_SECONDS 15

extern char **environ;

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
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateQueryPool)                                                                           \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdCopyQueryPoolResults)                                                                   \
    X(vkCmdUpdateBuffer)                                                                           \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

struct entry
{
    uint32_t dst_index, src_index, next;
};

/* The buffer of vkupdate.comp. */
struct data
{
    struct entry list[QUERIES];
    uint64_t results[QUERIES], gathered[QUERIES];
    uint32_t steps[QUERIES];
};

static VkInstance instance;
static VkPhysicalDevice physical;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkBuffer buffer;
static struct data *data;
static VkImage depth_image;
static VkImageView depth_view;
static VkPipelineLayout layout;
static VkDescriptorSet set;
static VkPipeline pipeline;
static VkCommandBuffer cmd;
static VkFence fence;
static VkQueryPool queries;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkupdate: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkupdate: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static bool create_device(void)
{
    const VkQueueFlags want = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &enable13,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkupdate: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkupdate: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & want) == want) break;
    if (i == count)
    {
        printf("vkupdate: no queue family with graphics and compute\n");
        return false;
    }
    queue_family = i;
    queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags want,
                     VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = req->size };
    VkPhysicalDeviceMemoryProperties props;
    uint32_t i;

    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (i = 0; i < props.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) &&
            (props.memoryTypes[i].propertyFlags & want) == want)
            break;
    if (i == props.memoryTypeCount)
    {
        printf("vkupdate: no memory type with flags %#x in %#x\n", want, req->memoryTypeBits);
        return false;
    }
    alloc.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &alloc, NULL, memory), "vkAllocateMemory");
}

static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(struct data),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    void *map;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory"))
        return false;
    data = map;
    return true;
}

/* The depth attachment of the render pass. */
static bool create_depth(void)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_D32_SFLOAT,
                               .extent = { WIDTH, HEIGHT, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_D32_SFLOAT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0,
                                                              1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &depth_image), "vkCreateImage")) return false;
    view_info.image = depth_image;
    vkGetImageMemoryRequirements(device, depth_image, &req);
    return allocate(&req, 0, &memory) &&
           ok(vkBindImageMemory(device, depth_image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, &depth_view), "vkCreateImageView");
}

static bool create_pipeline(void)
{
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1 };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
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
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer_desc };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkupdate_comp),
                                             .pCode = vkupdate_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout"))
        return false;
    layout_info.pSetLayouts = &set_layout;
    set_alloc.pSetLayouts = &set_layout;
    if (!ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    write.dstSet = set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    pipeline_info.layout = layout;
    return ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
              "vkCreateShaderModule") &&
           ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline),
              "vkCreateComputePipelines");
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
    VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_OCCLUSION,
                                         .queryCount = QUERIES };

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool"))
        return false;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           ok(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool");
}

/* A barrier of the command buffer from <src> writes to <dst> accesses. */
static void barrier(VkPipelineStageFlags2 src, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst,
                    VkAccessFlags2 dst_access)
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

/* The render pass with the queries, which have no draw. Only the <first> one
 * needs the barrier that gives the image its layout: the fence orders the
 * submits. */
static void run_queries(bool first)
{
    VkImageMemoryBarrier2 to_depth = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
        .srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
        .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = depth_image,
        .subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 }
    };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .imageMemoryBarrierCount = 1,
                              .pImageMemoryBarriers = &to_depth };
    VkRenderingAttachmentInfo depth = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = depth_view,
                                        .imageLayout =
                                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { WIDTH, HEIGHT } },
                                  .layerCount = 1,
                                  .pDepthAttachment = &depth };
    uint32_t i;

    vkCmdResetQueryPool(cmd, queries, 0, QUERIES);
    if (first) vkCmdPipelineBarrier2(cmd, &info);
    vkCmdBeginRendering(cmd, &rendering);
    for (i = 0; i < QUERIES; i++)
    {
        vkCmdBeginQuery(cmd, queries, i, 0);
        vkCmdEndQuery(cmd, queries, i);
    }
    vkCmdEndRendering(cmd);
}

/* Runs the queries, copies their results, updates the lists, walks them with
 * the dispatch and waits. */
static bool run_submit(bool first)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    struct entry list[QUERIES];
    uint32_t i;

    for (i = 0; i < QUERIES; i++) list[i] = (struct entry){ i, i, ~0u };
    memset(data, 0xff, sizeof(*data));
    memset(data->list, 0, sizeof(data->list));
    if (!ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer")) return false;
    run_queries(first);
    vkCmdCopyQueryPoolResults(cmd, queries, 0, QUERIES, buffer, offsetof(struct data, results),
                              sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    vkCmdUpdateBuffer(cmd, buffer, offsetof(struct data, list), sizeof(list), list);
    barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

/* Counts the walks of the submit that took a step in <early>. Returns false
 * when a walk left no result, or without a step a sum other than the 0 of a
 * query without a draw. */
static bool check_results(uint32_t *early)
{
    uint32_t i;

    *early = 0;
    for (i = 0; i < QUERIES; i++)
    {
        if (data->steps[i] == ~0u)
        {
            printf("vkupdate: the dispatch wrote no result for query %u\n", i);
            return false;
        }
        if (data->steps[i]) (*early)++;
    }
    for (i = 0; i < QUERIES && !*early; i++)
    {
        if (data->gathered[i])
        {
            printf("vkupdate: query %u has %#llx samples, not 0\n", i,
                   (unsigned long long)data->gathered[i]);
            return false;
        }
    }
    return true;
}

static int run(void)
{
    uint32_t submits, early = 0, walks;

    if (!create_device() || !create_buffer() || !create_depth() || !create_pipeline() ||
        !create_commands())
        return 2;
    for (submits = 0; submits < SUBMITS; submits++)
    {
        if (!run_submit(!submits) || !check_results(&walks)) return 2;
        if (walks) early++;
    }
    printf("vkupdate: %u of %u dispatches read a list from before the update\n", early, SUBMITS);
    return early ? 1 : 0;
}

/* Loads the Vulkan library and runs the submits. Returns the exit status. */
static int run_process(const char *path)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                           .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_proc;
    PFN_vkCreateInstance create_instance;
    void *lib;

    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    if (!(lib = dlopen(path, RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkupdate: %s\n", dlerror());
        return 2;
    }
    get_proc = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    create_instance = get_proc ? (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance") : NULL;
    if (!create_instance)
    {
        printf("vkupdate: no vkCreateInstance in %s\n", path);
        return 2;
    }
    if (!ok(create_instance(&instance_info, NULL, &instance), "vkCreateInstance")) return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_proc(instance, #name)))                                           \
    {                                                                                              \
        printf("vkupdate: no %s\n", #name);                                                        \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    return run();
}

/* With "one" as the second argument it is one of the processes. They are
 * spawned, since Metal's compiler service does not work after a bare fork. */
int main(int argc, char **argv)
{
    char one[] = "one";
    char *args[] = { argv[0], argc > 1 ? argv[1] : NULL, one, NULL };
    int i, status, worst = 0;
    pid_t pid;

    if (argc == 3 && !strcmp(argv[2], one))
    {
        status = run_process(argv[1]);
        fflush(stdout);
        /* The process ends without vkDestroyDevice, which would wait for
         * work that did not end. */
        _exit(status);
    }
    if (argc != 2)
    {
        fprintf(stderr, "usage: vkupdate <libvulkan.1.dylib>\n");
        return 2;
    }
    for (i = 0; i < PROCESSES; i++)
    {
        if ((status = posix_spawn(&pid, argv[0], NULL, NULL, args, environ)))
        {
            printf("vkupdate: posix_spawn failed: %s\n", strerror(status));
            worst = 2;
        }
    }
    while (wait(&status) > 0)
    {
        status = WIFEXITED(status) ? WEXITSTATUS(status) : 2;
        if (status > worst) worst = status;
    }
    return worst;
}
