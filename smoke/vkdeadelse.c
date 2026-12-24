/*
 * vkdeadelse <libvulkan.1.dylib>: check that a compute shader with a branch
 * that never runs gets a pipeline and computes the right values (#450).
 * vkdeadelse.comp sets a state to 0, 1 or 2 and has nested ifs for each of
 * them, with more code behind the last else.
 *
 * Metal's compiler (macOS 27.3.1) crashes on such a shader, and the pipeline
 * fails. KosmicKrisp leaves the branch out with its workaround 26;
 * MESA_KK_DISABLE_WORKAROUNDS=26 brings it back and has to fail here. That
 * leaves a crash report of MTLCompilerService in the user's Library/Logs, so
 * only run it by hand.
 *
 * The work takes well under a second; each wait for it gives up after 5 s,
 * and a watchdog ends the program after 7 s. The program always ends with
 * _exit, without vkDestroyDevice or destructors.
 *
 * Prints one line per state. Exits with 2 when it cannot run (a failed setup
 * or submit) or its watchdog fires, else with 1 when a wait timed out or the
 * device was lost, 3 when the shader got no pipeline or wrote a wrong value, 0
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
#include <unistd.h>

#include "vkdeadelse.comp.h"

#define WAIT_NS 5000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 7
#define VALUES 20 /* the length of a[] in vkdeadelse.comp */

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
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The buffers of vkdeadelse.comp, at their bindings. */
enum
{
    INPUT,
    OUTPUT,
    BUFFERS
};

struct input
{
    uint32_t first;
    uint32_t second;
    float a[VALUES];
};

static VkInstance instance;
static VkPhysicalDevice physical;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkBuffer buffers[BUFFERS];
static void *maps[BUFFERS];

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkdeadelse: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkdeadelse: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* Picks the first device and a queue family with compute, and creates the
 * device. */
static bool create_device(void)
{
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1;
    VkResult res = vkEnumeratePhysicalDevices(instance, &count, &physical);

    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkdeadelse: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkdeadelse: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (queue_family < count && !(families[queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        queue_family++;
    if (queue_family == count)
    {
        printf("vkdeadelse: no queue family with compute\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* Creates buffer <which>, host-visible, coherent and mapped. */
static bool create_buffer(uint32_t which)
{
    const VkMemoryPropertyFlags want =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = which == INPUT ? sizeof(struct input) : 4 * sizeof(float),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffers[which]), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffers[which], &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (i = 0; i < types.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) && (types.memoryTypes[i].propertyFlags & want) == want)
            break;
    if (i == types.memoryTypeCount)
    {
        printf("vkdeadelse: no memory type with flags %#x in %#x\n", want, req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") &&
           ok(vkBindBufferMemory(device, buffers[which], memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &maps[which]), "vkMapMemory");
}

/* The layout of vkdeadelse.comp and a set with both buffers. */
static bool create_layout(VkPipelineLayout *layout, VkDescriptorSet *set)
{
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BUFFERS };
    VkDescriptorSetLayoutBinding bindings[BUFFERS];
    VkDescriptorBufferInfo infos[BUFFERS];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BUFFERS,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1,
                                              .pSetLayouts = &set_layout };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = BUFFERS,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = infos };
    uint32_t i;

    for (i = 0; i < BUFFERS; i++)
    {
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL };
        infos[i] = (VkDescriptorBufferInfo){ buffers[i], 0, VK_WHOLE_SIZE };
    }
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, layout), "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &set_alloc.descriptorPool),
            "vkCreateDescriptorPool") ||
        !ok(vkAllocateDescriptorSets(device, &set_alloc, set), "vkAllocateDescriptorSets"))
        return false;
    write.dstSet = *set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

/* Dispatches <pipeline> once and waits for it. Returns 0 when it completed,
 * 1 when the wait timed out or the device was lost, 2 on another error. */
static int dispatch(VkPipeline pipeline, VkPipelineLayout layout, VkDescriptorSet set)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    VkFence fence;
    VkResult res;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &to_host, 0, NULL, 0, NULL);
    submit.pCommandBuffers = &cmd;
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit"))
        return 2;
    res = vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS);
    if (res == VK_TIMEOUT || res == VK_ERROR_DEVICE_LOST)
    {
        printf("vkdeadelse: the work did not end: the wait returned %d\n", (int)res);
        return 1;
    }
    return ok(res, "vkWaitForFences") ? 0 : 2;
}

static int run(void)
{
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkdeadelse_comp),
                                             .pCode = vkdeadelse_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    struct input *input;
    const float *result;
    VkDescriptorSet set;
    VkPipeline pipeline;
    uint32_t state, i;
    int status, wrong = 0;

    if (!create_device()) return 2;
    for (i = 0; i < BUFFERS; i++)
        if (!create_buffer(i)) return 2;
    if (!create_layout(&pipeline_info.layout, &set) ||
        !ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return 2;
    if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline),
            "vkCreateComputePipelines"))
        return 3;
    input = maps[INPUT];
    result = maps[OUTPUT];
    for (i = 0; i < VALUES; i++) input->a[i] = (float)(i + 1);
    for (state = 0; state < 3; state++)
    {
        bool right;

        input->first = state > 0;
        input->second = state == 2;
        memset(maps[OUTPUT], 0xee, 4 * sizeof(float));
        if ((status = dispatch(pipeline, pipeline_info.layout, set))) return status;
        /* Only the last else changes the first three from 0. */
        right = !result[0] && !result[1] && !result[2] && result[3] == input->a[VALUES - 1];
        printf("vkdeadelse: state %u: %g %g %g %g, %s\n", state, result[0], result[1], result[2],
               result[3], right ? "right" : "wrong");
        wrong |= !right;
    }
    return wrong ? 3 : 0;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkdeadelse",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    void *loader;
    int status;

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
        printf("vkdeadelse: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkdeadelse: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkdeadelse: the loader has no %s\n", #name);                                       \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    status = run();
    fflush(stdout);
    _exit(status);
}
