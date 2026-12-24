/*
 * vkbitcount <libvulkan.1.dylib>: check that a compute shader counts the bits
 * of a 32-bit or 64-bit value right when the value is a sign-extended 16-bit
 * one or a comparison's mask of all ones or zeros (#544). A pipeline each of
 * vkbitcount.comp makes such a value in one way and counts its bits or finds
 * its highest one. Two more do the same to a whole 32-bit value, and five
 * count the bits of 16-bit and 8-bit values without widening them.
 *
 * Metal's compiler (macOS 27.3.1) counts only the low 16 bits of a value it
 * knows to be sign-extended. KosmicKrisp avoids that with its workaround 25;
 * MESA_KK_DISABLE_WORKAROUNDS=25 brings it back and has to fail here in the
 * first six forms. The masks pass there: NIR replaces the count of a selection
 * between two constants with a selection between two counts, so Metal does not
 * see the first two, and it counts the others right. Without that folding the
 * first two need the workaround as well.
 *
 * The work takes well under a second; each wait for it gives up after 5 s,
 * and a watchdog ends the program after 7 s. The program always ends with
 * _exit, without vkDestroyDevice or destructors.
 *
 * Prints one line per form. Exits with 2 when it cannot run (a missing
 * feature, a failed setup or submit) or its watchdog fires, else with 1 when
 * a wait timed out or the device was lost, 3 when a count was wrong, 0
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

#include "vkbitcount.comp.h"

#define WAIT_NS 5000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 7
#define GROUP_SIZE 32 /* local_size_x of vkbitcount.comp */
#define INVOCATIONS 65536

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

/* The bindings of vkbitcount.comp. */
enum
{
    INPUTS,
    RESULTS,
    BUFFERS
};

/* The values of FORM in vkbitcount.comp. */
enum
{
    SHORT_CAST,
    SHORT_SHIFTS,
    HIGH_HALF,
    SHORT_HIGHEST,
    SHORT_VECTOR,
    SHORT_LONG,
    MASK,
    MASK_HIGHEST,
    MASK_BRANCH,
    MASK_NESTED,
    MASK_XOR,
    MASK_LOOP,
    WHOLE,
    WHOLE_HIGHEST,
    IN_16,
    CHAR_IN_16,
    IN_8,
    MASK_IN_16,
    MASK_IN_8,
    FORMS
};

static const char *const form_names[FORMS] = {
    "bits of a 16-bit value",       "bits of a value shifted up and down by 16",
    "bits of a value's high half",  "highest bit of a 16-bit value",
    "bits of two 16-bit values",    "bits of a 16-bit value in 64 bits",
    "bits of a mask",               "highest bit of a mask",
    "bits of a mask from a branch", "bits of a mask from two selections",
    "bits of two masks' xor",       "bits of a mask from a loop",
    "bits of a 32-bit value",       "highest bit of a 32-bit value",
    "bits of a value in 16 bits",   "bits of an 8-bit value in 16 bits",
    "bits of a value in 8 bits",    "bits of a mask in 16 bits",
    "bits of a mask in 8 bits"
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkBuffer buffers[BUFFERS];
static void *maps[BUFFERS];

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkbitcount: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkbitcount: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* The input word of invocation <i>: every value of the low 16 bits, below
 * high bits that differ from one word to the next. */
static uint32_t input(uint32_t i)
{
    return i | (i * 0x9e3779b1u & 0xffff0000u);
}

static uint32_t count(uint32_t value)
{
    return (uint32_t)__builtin_popcount(value);
}

static uint32_t highest(uint32_t value)
{
    return value ? 31 - (uint32_t)__builtin_clz(value) : UINT32_MAX;
}

/* What <form> has to give in invocation <i>. */
static uint32_t expected(uint32_t form, uint32_t i)
{
    const uint32_t x = input(i), y = input(i ^ 1), extended = (uint32_t)(int16_t)x;
    const bool greater = x > y, high = x > 0x40000000u;

    switch (form)
    {
    case SHORT_CAST:
    case SHORT_SHIFTS: return count(extended);
    case HIGH_HALF: return count((uint32_t)((int32_t)x >> 16));
    case SHORT_HIGHEST: return highest(extended);
    case SHORT_VECTOR: return count(extended) | count((uint32_t)(int16_t)y) << 8;
    case SHORT_LONG: return (uint32_t)__builtin_popcountll((uint64_t)(int16_t)x);
    case MASK:
    case MASK_BRANCH: return greater ? 32 : 0;
    case MASK_HIGHEST: return greater ? 31 : UINT32_MAX;
    case MASK_NESTED: return greater ? 32 : high ? 17 : 0;
    case MASK_XOR: return greater != high ? 32 : 0;
    case MASK_LOOP: return y > x || input(i ^ 2) > x || input(i ^ 3) > x ? 32 : 0;
    case WHOLE: return count(x);
    case WHOLE_HIGHEST: return highest(x);
    case IN_16: return count((uint16_t)x);
    case CHAR_IN_16: return count((uint16_t)(int8_t)x);
    case IN_8: return count((uint8_t)x);
    case MASK_IN_16: return greater ? 16 : 0;
    default: return greater ? 8 : 0;
    }
}

/* Picks the first device and a queue family with compute, and creates the
 * device. */
static bool create_device(void)
{
    static const char *const extension = VK_KHR_MAINTENANCE_9_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceMaintenance9FeaturesKHR maintenance9 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_9_FEATURES_KHR
    };
    VkPhysicalDeviceShaderFloat16Int8Features int8 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES,
        .pNext = &maintenance9
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &int8 };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &features,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info,
                                       .enabledExtensionCount = 1,
                                       .ppEnabledExtensionNames = &extension };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkbitcount: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkbitcount: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!maintenance9.maintenance9 || !int8.shaderInt8 || !features.features.shaderInt16 ||
        !features.features.shaderInt64)
    {
        printf("vkbitcount: the device lacks maintenance9, shaderInt8, shaderInt16 or "
               "shaderInt64\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    if (i == count)
    {
        printf("vkbitcount: no queue family with compute\n");
        return false;
    }
    queue_family = i;
    queue_info.queueFamilyIndex = i;

    memset(&features.features, 0, sizeof(features.features));
    features.features.shaderInt16 = VK_TRUE;
    features.features.shaderInt64 = VK_TRUE;
    int8.shaderFloat16 = VK_FALSE;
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
                                .size = INVOCATIONS * sizeof(uint32_t),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    uint32_t i;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffers[which]), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffers[which], &req);
    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & want) == want)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vkbitcount: no memory type with flags %#x in %#x\n", want, req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    if (!ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") ||
        !ok(vkBindBufferMemory(device, buffers[which], memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &maps[which]), "vkMapMemory"))
        return false;
    return true;
}

/* A pipeline of vkbitcount.comp per form, their layout and a set with every
 * buffer. */
static bool create_pipelines(VkPipeline *pipelines, VkPipelineLayout *layout, VkDescriptorSet *set)
{
    static const VkSpecializationMapEntry entry = { 0, 0, sizeof(uint32_t) };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, BUFFERS };
    VkDescriptorSetLayoutBinding bindings[BUFFERS];
    VkDescriptorBufferInfo infos[BUFFERS];
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = BUFFERS,
        .pBindings = bindings
    };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1 };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1 };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkbitcount_comp),
                                             .pCode = vkbitcount_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkSpecializationInfo specialization = { 1, &entry, sizeof(uint32_t), NULL };
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    uint32_t i;

    for (i = 0; i < BUFFERS; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL };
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
    for (i = 0; i < BUFFERS; i++)
    {
        infos[i] = (VkDescriptorBufferInfo){ buffers[i], 0, VK_WHOLE_SIZE };
        write.dstBinding = i;
        write.pBufferInfo = &infos[i];
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
    pipeline_info.layout = *layout;
    pipeline_info.stage.pSpecializationInfo = &specialization;
    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return false;
    for (i = 0; i < FORMS; i++)
    {
        specialization.pData = &i;
        if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                         &pipelines[i]),
                "vkCreateComputePipelines"))
            return false;
    }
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
    VkCommandPool pool;
    VkCommandBuffer cmd;
    VkFence fence;
    VkResult res;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &pool), "vkCreateCommandPool")) return 2;
    cmd_info.commandPool = pool;
    if (!ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(cmd, INVOCATIONS / GROUP_SIZE, 1, 1);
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
        printf("vkbitcount: the work did not end: the wait returned %d\n", (int)res);
        return 1;
    }
    return ok(res, "vkWaitForFences") ? 0 : 2;
}

static int run(void)
{
    const uint32_t *results;
    VkPipeline pipelines[FORMS];
    VkPipelineLayout layout;
    VkDescriptorSet set;
    uint32_t *inputs, form, wrong, first, i;
    int status, result = 0;

    if (!create_device()) return 2;
    for (i = 0; i < BUFFERS; i++)
        if (!create_buffer(i)) return 2;
    if (!create_pipelines(pipelines, &layout, &set)) return 2;
    inputs = maps[INPUTS];
    results = maps[RESULTS];
    for (i = 0; i < INVOCATIONS; i++) inputs[i] = input(i);
    for (form = 0; form < FORMS; form++)
    {
        /* No form gives this value. */
        memset(maps[RESULTS], 0xee, INVOCATIONS * sizeof(uint32_t));
        if ((status = dispatch(pipelines[form], layout, set))) return status;
        for (i = wrong = first = 0; i < INVOCATIONS; i++)
            if (results[i] != expected(form, i) && !wrong++) first = i;
        printf("vkbitcount: %s: %u wrong", form_names[form], wrong);
        if (wrong)
        {
            printf(", the first is %u, not %u, for %#x", results[first], expected(form, first),
                   input(first));
            result = 3;
        }
        printf("\n");
    }
    return result;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkbitcount",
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
        printf("vkbitcount: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkbitcount: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkbitcount: the loader has no %s\n", #name);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    status = run();
    fflush(stdout);
    _exit(status);
}
