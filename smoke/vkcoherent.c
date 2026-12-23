/*
 * vkcoherent <libvulkan.1.dylib>: check that workgroups that wait for each
 * other's stores to a coherent buffer finish, as those that cull for Unreal
 * Engine 5's Nanite do (#170). KosmicKrisp had two faults that kept them
 * waiting, and each has its rounds:
 *
 * - "scans": the loop has a subgroup prefix sum. Lowered to shuffles, it let
 *   the workgroups that wait keep others, that had work, from running.
 * - "loads": the loop has only barriers of the workgroup's memory. Metal's
 *   coherent loads then did not see another workgroup's store any more.
 *
 * Each round walks a tree of NODES nodes through a queue in a coherent buffer
 * (vkcoherent.comp). The shader gives up after a bounded number of turns, some
 * 20 ms on an M5 Max, so a fault fails the check and does not hang the GPU.
 * Every node has to be visited once, none may be pending, and no workgroup may
 * have given up.
 *
 * Prints a line per round. Exits with 2 when a round cannot run (a failed
 * setup, submit or wait) or the watchdog fires, else with 1 when a round has
 * a wrong result, 0 otherwise. Build it against the Vulkan headers (-I) the
 * loader was built with.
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

#include "vkcoherent.comp.h"

#define NODES 4194304u /* as in vkcoherent.comp */
#define ROUNDS 4
#define WAIT_NS 3000000000ull
#define WATCHDOG_SECONDS 8

static const struct
{
    bool scans;
    uint32_t groups;
} rounds[ROUNDS] = { { true, 4096 }, { true, 4096 }, { false, 1440 }, { false, 4096 } };

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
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
    X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The State buffer of vkcoherent.comp. */
struct state
{
    uint32_t taken, filled, pending, turns, gave_up;
};

enum { STATE, QUEUE, VISITS, BUFFERS };

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static void *maps[BUFFERS];
static VkPipelineLayout pipeline_layout;
static VkPipeline pipelines[2]; /* without and with SCANS */
static VkDescriptorSet set;
static VkCommandBuffer cmd;
static VkFence fence;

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

static bool create_device(void)
{
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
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

/* A mapped storage buffer, left to the end of the process. */
static bool create_buffer(VkDeviceSize size, VkBuffer *buffer, void **map)
{
    const VkMemoryPropertyFlags flags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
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

static bool create_pipeline(void)
{
    static const VkDeviceSize sizes[BUFFERS] = { sizeof(struct state), NODES * sizeof(uint32_t),
                                                 NODES * sizeof(uint32_t) };
    VkDescriptorSetLayoutBinding bindings[BUFFERS];
    VkDescriptorBufferInfo buffers[BUFFERS];
    VkWriteDescriptorSet writes[BUFFERS];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BUFFERS,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BUFFERS };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkcoherent_comp),
                                             .pCode = vkcoherent_comp };
    VkBool32 scans;
    VkSpecializationMapEntry constant = { .constantID = 0, .size = sizeof(scans) };
    VkSpecializationInfo constants = { .mapEntryCount = 1,
                                       .pMapEntries = &constant,
                                       .dataSize = sizeof(scans),
                                       .pData = &scans };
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
    VkDescriptorPool pool;
    VkCommandPool cmd_pool;
    uint32_t i;

    for (i = 0; i < BUFFERS; i++)
    {
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL };
        buffers[i] = (VkDescriptorBufferInfo){ VK_NULL_HANDLE, 0, VK_WHOLE_SIZE };
        if (!create_buffer(sizes[i], &buffers[i].buffer, &maps[i])) return false;
    }
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    for (i = 0; i < BUFFERS; i++)
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstSet = set,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                            .pBufferInfo = &buffers[i] };
    vkUpdateDescriptorSets(device, BUFFERS, writes, 0, NULL);

    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return false;
    pipeline_info.layout = pipeline_layout;
    for (scans = VK_FALSE; scans <= VK_TRUE; scans++)
        if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                         &pipelines[scans]),
                "vkCreateComputePipelines"))
            return false;
    if (!ok(vkCreateCommandPool(device, &cmd_pool_info, NULL, &cmd_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = cmd_pool;
    return ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

static int run_round(bool scans, uint32_t count)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    const volatile struct state *state = maps[STATE];
    const uint32_t *visits = maps[VISITS];
    uint32_t i, wrong = 0;
    bool good;

    /* The root is in the queue. */
    memset(maps[QUEUE], 0xff, NODES * sizeof(uint32_t));
    *(uint32_t *)maps[QUEUE] = 0;
    memset(maps[VISITS], 0, NODES * sizeof(uint32_t));
    *(struct state *)maps[STATE] = (struct state){ .filled = 1, .pending = 1 };

    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[scans]);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdDispatch(cmd, count, 1, 1);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences"))
        return 2;

    for (i = 0; i < NODES; i++)
        wrong += visits[i] != 1;
    good = !wrong && !state->pending && !state->gave_up && state->filled == NODES;
    printf("vkcoherent: %s, %u groups: %s, %u turns, %u groups gave up, %u nodes pending, "
           "%u of %u not visited once\n",
           scans ? "scans" : "loads", count, good ? "ok" : "wrong", state->turns, state->gave_up,
           state->pending, wrong, NODES);
    return good ? 0 : 1;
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
    int i, status = 0;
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
    if (!create_device() || !create_pipeline()) return 2;
    for (i = 0; i < ROUNDS; i++)
    {
        int result = run_round(rounds[i].scans, rounds[i].groups);

        if (result == 2) return 2;
        status |= result;
    }
    vkDestroyDevice(device, NULL);
    return status;
}
