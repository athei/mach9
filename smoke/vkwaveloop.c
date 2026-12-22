/*
 * vkwaveloop <libvulkan.1.dylib>: check that a subgroup operation in a block
 * that then leaves its loop covers the invocations that leave in that
 * iteration, not all that were in the loop. Metal's compiler moves such a
 * block behind the loop, and KosmicKrisp keeps it inside with
 * KK_WORKAROUND_9. HLSL shaders loop over the values of a wave this way, and
 * DXC marks the break so that the block stays (dx.break).
 *
 * One dispatch of vkwaveloop.comp, a workgroup of GROUP_SIZE invocations.
 * Each writes its lane and, from the lanes the shader wrote, the program
 * computes what every result has to be:
 *
 *   waterfall   a sum in the only block that leaves the loop
 *   two breaks  a count on both sides of a branch that leave the loop
 *   behind      a sum behind the loops, which has every invocation again
 *
 * Prints a line per result. Exits with 2 when it could not run, a failed
 * setup, submit or wait included, else with 1 when a result was wrong, 0
 * otherwise. A watchdog ends a run that hangs with 2 after a few seconds.
 * MESA_KK_DISABLE_WORKAROUNDS=9 is its fault case: the first two results are
 * then wrong for as long as Metal needs the workaround. Build it against the
 * Vulkan headers (-I) the loader was built with.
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

#include "vkwaveloop.comp.h"

#define GROUP_SIZE 64 /* local_size_x of vkwaveloop.comp */
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceProperties2)                                                              \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkAllocateMemory)                                                                            \
    X(vkBindBufferMemory)                                                                          \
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
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkBuffer buffer;
static uint32_t (*results)[4];
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static VkDescriptorSet set;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkwaveloop: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkwaveloop: no result within the watchdog's limit\n";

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

static bool create_device(void)
{
    const VkSubgroupFeatureFlags needed = VK_SUBGROUP_FEATURE_BASIC_BIT |
                                          VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
                                          VK_SUBGROUP_FEATURE_BALLOT_BIT;
    VkPhysicalDeviceSubgroupProperties subgroup = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES
    };
    VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                          .pNext = &subgroup };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkwaveloop: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties2(physical, &props);
    printf("vkwaveloop: device %s, driverVersion %#x, subgroups of %u\n",
           props.properties.deviceName, props.properties.driverVersion, subgroup.subgroupSize);
    if ((subgroup.supportedOperations & needed) != needed)
    {
        printf("vkwaveloop: the device lacks subgroup operations: %#x of %#x\n",
               subgroup.supportedOperations & needed, needed);
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    if (i == count)
    {
        printf("vkwaveloop: no queue family with compute\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* The mapped output buffer, filled with a value no result has. */
static bool create_buffer(void)
{
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = GROUP_SIZE * sizeof(*results),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (i = 0; i < types.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (types.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == types.memoryTypeCount)
    {
        printf("vkwaveloop: no host-visible memory type\n");
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    if (!ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&results), "vkMapMemory"))
        return false;
    memset(results, 0xff, GROUP_SIZE * sizeof(*results));
    return true;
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
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &size };
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = 1,
                                          .pSetLayouts = &set_layout };
    VkDescriptorBufferInfo buffer_info = { .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer_info };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkwaveloop_comp),
                                             .pCode = vkwaveloop_comp };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &alloc.descriptorPool),
            "vkCreateDescriptorPool") ||
        !ok(vkAllocateDescriptorSets(device, &alloc, &set), "vkAllocateDescriptorSets") ||
        !ok(vkCreateShaderModule(device, &module_info, NULL, &info.stage.module),
            "vkCreateShaderModule"))
        return false;
    buffer_info.buffer = buffer;
    write.dstSet = set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    info.layout = pipeline_layout;
    return ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
              "vkCreateComputePipelines");
}

static bool dispatch(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkCommandBuffer cmd;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkFence fence;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &barrier, 0, NULL, 0, NULL);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
}

/* key() of vkwaveloop.comp. */
static uint32_t key(uint32_t i)
{
    return (i * i + i / 3) % 5;
}

/* Compares each invocation's results with those over the invocations of its
 * subgroup; returns whether all are right. */
static bool check_results(void)
{
    static const char *const names[] = { "waterfall", "two breaks", "behind" };
    unsigned wrong[3] = { 0 }, k;
    uint32_t i, j;

    for (i = 0; i < GROUP_SIZE; i++)
    {
        uint32_t want[3] = { 0, i & 1 ? 0 : 1000, 0 };

        for (j = 0; j < GROUP_SIZE; j++)
        {
            if (results[j][0] >> 16 != results[i][0] >> 16) continue;
            want[2] += key(j) + 1;
            if (key(j) != key(i)) continue;
            want[0] += key(j) + 1;
            want[1] += (i & 1) == (j & 1);
        }
        for (k = 0; k < 3; k++)
            if (results[i][k + 1] != want[k] && !wrong[k]++)
                printf("vkwaveloop: %s: invocation %u has %u, expected %u\n", names[k], i,
                       results[i][k + 1], want[k]);
    }
    for (k = 0; k < 3; k++)
        if (wrong[k])
            printf("vkwaveloop: %s: %u of %u invocations wrong\n", names[k], wrong[k], GROUP_SIZE);
        else
            printf("vkwaveloop: %s: ok\n", names[k]);
    return !wrong[0] && !wrong[1] && !wrong[2];
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkwaveloop",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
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
        printf("vkwaveloop: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkwaveloop: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkwaveloop: the loader has no %s\n", #name);                                       \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_buffer() || !create_pipeline() || !dispatch()) return 2;
    return check_results() ? 0 : 1;
}
