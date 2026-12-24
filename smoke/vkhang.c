/*
 * vkhang <libvulkan.1.dylib> hang|held: check that KosmicKrisp loses the
 * device when a compute dispatch does not end, and only then. A Metal 4
 * queue lets such a dispatch run on with no error, and the signals after it
 * do not run, so a wait on them would never return; KosmicKrisp loses the
 * device once a command buffer has not completed 10 s after it could start
 * (#336). Each case runs in a process of its own, with vkhang.comp:
 *
 *   hang   one invocation loops on a word nothing writes. The wait for the
 *          submit's signal has to return VK_ERROR_DEVICE_LOST 9 to 20 s
 *          after the submit; it gives up at 20 s. KosmicKrisp's error line
 *          counts one outstanding command buffer, without waits, and names
 *          the shader with SHADER_NAME, which the SPIR-V has in an OpString
 *          as vkd3d-proton writes it. Metal cannot cancel the dispatch and
 *          vkDestroyDevice would wait for it, so the process then ends with
 *          _exit, without vkDestroyDevice or destructors, and its exit ends
 *          the GPU work. The dispatch also ends by itself after a bounded
 *          number of iterations, about a minute on an M5 Max.
 *          Two more threads start calls while the dispatch runs: 1 s after
 *          it, the creation of a pipeline with a 64-bit image atomic
 *          (vkatomic64.comp), which KosmicKrisp runs under a lock and lets
 *          wait until the submitted work has ended, and 5 s after it, a
 *          submit, which waits for that creation. Both have to return at
 *          9 s or later, the submit within 1 s of the wait's return and with
 *          VK_ERROR_DEVICE_LOST, the creation within 3 s of it, as Metal
 *          compiles the pipeline only then (#546).
 *   held   a submit waits on a timeline value that the host signals 12 s
 *          later from another thread, while the main thread waits for the
 *          submit's own signal. The runtime holds the submit back until the
 *          value is signaled, so nothing committed is old: the wait has to
 *          return VK_SUCCESS after the host signal, the device must not be
 *          lost, and vkDestroyDevice then returns. KosmicKrisp warns at 10 s
 *          that the waited value is not pending, with no command buffer
 *          outstanding.
 *
 * bundle-wine.sh checks those lines, which go to the standard error.
 *
 * Run the held case once the GPU is idle: KosmicKrisp counts the time a
 * command buffer waits behind other work on the GPU, the dispatch of a hang
 * case that is still running included.
 *
 * Prints a line per result. Exits with 2 when the case cannot run (a missing
 * feature, a failed setup or submit) or its watchdog fires, else with 1 when
 * the hang case's wait timed out (no limit), 4 when it returned anything
 * else or outside 9 to 20 s, 5 when the pipeline creation or the submit
 * beside it did not end as it has to, 3 when the held case lost the device
 * or did not complete, 0 otherwise. Build it against the Vulkan headers (-I)
 * the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "vkatomic64.comp.h"
#include "vkhang.comp.h"

/* bundle-wine.sh looks for it in KosmicKrisp's error line. */
#define SHADER_NAME "0336033603360336.dxil"
#define NAME_WORDS (2 + (sizeof(SHADER_NAME) + 3) / 4)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

#define HELD_SIGNAL_SECONDS 12
#define HELD_WAIT_NS 30000000000ull
#define HANG_LOST_MIN_SECONDS 9.0
#define HANG_LOST_MAX_SECONDS 20
#define LOCK_PIPELINE_SECONDS 1
#define LOCK_SUBMIT_SECONDS 5
#define LATE_PIPELINE_SECONDS 3.0
#define LATE_SUBMIT_SECONDS 1.0
#define LIMIT_CHUNKS 1000000u /* about 56 s of chunks on an M5 Max */
/* About 3 times the slowest clean run of each case on an M5 Max. */
#define HANG_WATCHDOG_SECONDS 30
#define HELD_WATCHDOG_SECONDS 36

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
    X(vkCreateSemaphore)                                                                           \
    X(vkSignalSemaphore)                                                                           \
    X(vkWaitSemaphores)                                                                            \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The buffer of vkhang.comp. */
struct ctl
{
    uint32_t stop, chunks, how, sink;
};

/* The device with what a case needs. The objects other than the device are
 * left to vkDestroyDevice or the end of the process. */
struct dev
{
    VkDevice device;
    VkQueue queue;
    VkCommandBuffer cmd;
    VkSemaphore wait, done;
    volatile struct ctl *ctl;
    struct timespec start;
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkhang: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkhang: no result within the watchdog's limit\n";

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

static bool pick_physical(void)
{
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features12 };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkhang: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("vkhang: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (!features12.timelineSemaphore)
    {
        printf("vkhang: the device lacks timeline semaphores\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    if (i == count)
    {
        printf("vkhang: no queue family with compute\n");
        return false;
    }
    queue_family = i;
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

static bool create_timeline(VkDevice device, VkSemaphore *out)
{
    VkSemaphoreTypeCreateInfo type = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                       .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
                                   .pNext = &type };

    return ok(vkCreateSemaphore(device, &info, NULL, out), "vkCreateSemaphore");
}

/* Copies the SPIR-V of vkhang.comp to <out> with an OpString of SHADER_NAME
 * ahead of its first OpSource, where the debug instructions start. */
static bool name_shader(uint32_t out[ARRAY_SIZE(vkhang_comp) + NAME_WORDS])
{
    const uint32_t op_source = 3, op_string = 7, header_words = 5;
    const size_t words = ARRAY_SIZE(vkhang_comp);
    size_t at = header_words;

    while (at < words && (vkhang_comp[at] & 0xffff) != op_source) at += vkhang_comp[at] >> 16;
    if (at >= words)
    {
        printf("vkhang: no OpSource in vkhang.comp.h\n");
        return false;
    }
    memcpy(out, vkhang_comp, at * 4);
    memset(out + at, 0, NAME_WORDS * 4);
    out[at] = (uint32_t)NAME_WORDS << 16 | op_string;
    out[at + 1] = out[3]++; /* the bound of the ids */
    memcpy(out + at + 2, SHADER_NAME, sizeof(SHADER_NAME));
    memcpy(out + at + NAME_WORDS, vkhang_comp + at, (words - at) * 4);
    return true;
}

/* A device with the pipeline of vkhang.comp, its control buffer bound, and a
 * command buffer recorded with one dispatch of <limit> chunks. With
 * <image_atomics>, the device can also run vkatomic64.comp. */
static bool create_dev(uint32_t limit, bool image_atomics, struct dev *d)
{
    static const char *const extension = VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME;
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT enable_atomics = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT,
        .shaderImageInt64Atomics = VK_TRUE
    };
    VkPhysicalDeviceFeatures enable = { .shaderInt64 = VK_TRUE };
    VkPhysicalDeviceVulkan12Features enable12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = image_atomics ? &enable_atomics : NULL,
        .timelineSemaphore = VK_TRUE
    };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueFamilyIndex = queue_family,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &enable12,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info,
                                       .enabledExtensionCount = image_atomics ? 1 : 0,
                                       .ppEnabledExtensionNames = &extension,
                                       .pEnabledFeatures = image_atomics ? &enable : NULL };
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = sizeof(struct ctl),
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
    };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1 };
    uint32_t code[ARRAY_SIZE(vkhang_comp) + NAME_WORDS];
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(code),
                                             .pCode = code };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkCommandPoolCreateInfo cmd_pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                              .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkDescriptorBufferInfo buffer_desc = { VK_NULL_HANDLE, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstBinding = 0,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer_desc };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkBuffer buffer;
    VkDescriptorSetLayout set_layout;
    VkPipelineLayout pipeline_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set;
    VkPipeline pipeline;
    VkCommandPool cmd_pool;
    void *map;
    int type;

    if (!ok(vkCreateDevice(physical, &device_info, NULL, &d->device), "vkCreateDevice"))
        return false;
    vkGetDeviceQueue(d->device, queue_family, 0, &d->queue);

    if (!ok(vkCreateBuffer(d->device, &buffer_info, NULL, &buffer), "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(d->device, buffer, &req);
    type = find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type < 0)
    {
        printf("vkhang: no host-visible coherent memory type in %#x\n", req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = (uint32_t)type;
    if (!ok(vkAllocateMemory(d->device, &alloc, NULL, &memory), "vkAllocateMemory") ||
        !ok(vkBindBufferMemory(d->device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(d->device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory"))
        return false;
    memset(map, 0, sizeof(struct ctl));
    d->ctl = map;

    if (!ok(vkCreateDescriptorSetLayout(d->device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout"))
        return false;
    layout_info.pSetLayouts = &set_layout;
    set_alloc.pSetLayouts = &set_layout;
    if (!ok(vkCreatePipelineLayout(d->device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(d->device, &pool_info, NULL, &pool), "vkCreateDescriptorPool"))
        return false;
    set_alloc.descriptorPool = pool;
    if (!ok(vkAllocateDescriptorSets(d->device, &set_alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    buffer_desc.buffer = buffer;
    write.dstSet = set;
    vkUpdateDescriptorSets(d->device, 1, &write, 0, NULL);

    if (!name_shader(code) ||
        !ok(vkCreateShaderModule(d->device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return false;
    pipeline_info.layout = pipeline_layout;
    if (!ok(vkCreateComputePipelines(d->device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                     &pipeline),
            "vkCreateComputePipelines"))
        return false;

    if (!ok(vkCreateCommandPool(d->device, &cmd_pool_info, NULL, &cmd_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = cmd_pool;
    if (!ok(vkAllocateCommandBuffers(d->device, &cmd_info, &d->cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(d->cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    vkCmdBindPipeline(d->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(d->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdPushConstants(d->cmd, pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(limit),
                       &limit);
    vkCmdDispatch(d->cmd, 1, 1, 1);
    return ok(vkEndCommandBuffer(d->cmd), "vkEndCommandBuffer") &&
           create_timeline(d->device, &d->wait) && create_timeline(d->device, &d->done);
}

/* Submits the command buffer, waiting on value 1 of d->wait when <wait> is
 * set, and signaling value 1 of d->done. */
static bool submit(struct dev *d, bool wait)
{
    const uint64_t one = 1;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkTimelineSemaphoreSubmitInfo timeline = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = wait ? 1 : 0,
        .pWaitSemaphoreValues = &one,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &one
    };
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .pNext = &timeline,
                          .waitSemaphoreCount = wait ? 1 : 0,
                          .pWaitSemaphores = &d->wait,
                          .pWaitDstStageMask = &stage,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &d->cmd,
                          .signalSemaphoreCount = 1,
                          .pSignalSemaphores = &d->done };

    return ok(vkQueueSubmit(d->queue, 1, &info, VK_NULL_HANDLE), "vkQueueSubmit");
}

static VkResult wait_done(struct dev *d, uint64_t timeout_ns)
{
    const uint64_t one = 1;
    VkSemaphoreWaitInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                 .semaphoreCount = 1,
                                 .pSemaphores = &d->done,
                                 .pValues = &one };

    return vkWaitSemaphores(d->device, &info, timeout_ns);
}

static void sleep_until(const struct timespec *t0, double seconds)
{
    double left;

    while ((left = seconds - seconds_since(t0)) > 0)
        usleep(left > 0.1 ? 100000 : (useconds_t)(left * 1e6) + 1);
}

/* The held case's host signal: signals d->wait 12 s after the submit. */
static void *held_signal(void *arg)
{
    struct dev *d = arg;
    VkSemaphoreSignalInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                                   .semaphore = d->wait,
                                   .value = 1 };

    sleep_until(&d->start, HELD_SIGNAL_SECONDS);
    if (!ok(vkSignalSemaphore(d->device, &info), "vkSignalSemaphore")) _exit(2);
    return NULL;
}

static int run_held(void)
{
    struct dev d;
    pthread_t thread;
    VkResult res;
    double at;

    if (!create_dev(1, false, &d)) return 2;
    clock_gettime(CLOCK_MONOTONIC, &d.start);
    if (!submit(&d, true)) return 2;
    pthread_create(&thread, NULL, held_signal, &d);
    res = wait_done(&d, HELD_WAIT_NS);
    at = seconds_since(&d.start);
    pthread_join(thread, NULL);
    printf("vkhang: held: the wait returned %d at %.1f s, host signal at %d s, %u chunk, how %u\n",
           (int)res, at, HELD_SIGNAL_SECONDS, d.ctl->chunks, d.ctl->how);
    if (res != VK_SUCCESS || at < HELD_SIGNAL_SECONDS || d.ctl->chunks != 1 || d.ctl->how != 2)
        return 3;
    vkDestroyDevice(d.device, NULL);
    return 0;
}

/* A call a thread makes while the hang case's dispatch runs. */
struct late_call
{
    struct dev *d;
    VkResult result;
    double at;
    atomic_bool returned;
};

static void late_call_end(struct late_call *call, VkResult result)
{
    call->result = result;
    call->at = seconds_since(&call->d->start);
    atomic_store(&call->returned, true);
}

/* Creates the pipeline of vkatomic64.comp. */
static void *late_pipeline(void *arg)
{
    struct late_call *call = arg;
    VkDevice device = call->d->device;
    VkDescriptorSetLayoutBinding bindings[3];
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkatomic64_comp),
                                             .pCode = vkatomic64_comp };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };
    VkPipeline pipeline;
    uint32_t i;

    for (i = 0; i < 3; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_info.layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        _exit(2);
    sleep_until(&call->d->start, LOCK_PIPELINE_SECONDS);
    late_call_end(call, vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL,
                                                 &pipeline));
    return NULL;
}

/* A submit without a command buffer that signals value 2 of d->done. */
static void *late_submit(void *arg)
{
    struct late_call *call = arg;
    const uint64_t two = 2;
    VkTimelineSemaphoreSubmitInfo timeline = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &two
    };
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .pNext = &timeline,
                          .signalSemaphoreCount = 1,
                          .pSignalSemaphores = &call->d->done };

    sleep_until(&call->d->start, LOCK_SUBMIT_SECONDS);
    late_call_end(call, vkQueueSubmit(call->d->queue, 1, &info, VK_NULL_HANDLE));
    return NULL;
}

/* Whether a call returned <expected> between 9 s and <end>, both counted from
 * the dispatch's submit, which this waits for. */
static bool late_call_ok(struct late_call *call, const char *what, VkResult expected, double end)
{
    while (!atomic_load(&call->returned) && seconds_since(&call->d->start) < end) usleep(10000);
    if (!atomic_load(&call->returned))
    {
        printf("vkhang: hang: %s has not returned at %.1f s\n", what,
               seconds_since(&call->d->start));
        return false;
    }
    printf("vkhang: hang: %s returned %d at %.1f s\n", what, (int)call->result, call->at);
    return call->result == expected && call->at >= HANG_LOST_MIN_SECONDS && call->at < end;
}

/* Ends the process with _exit: the dispatch may still run, and
 * vkDestroyDevice would wait for it. */
static int run_hang(void)
{
    struct late_call pipeline = { .result = VK_SUCCESS }, late = { .result = VK_SUCCESS };
    struct dev d;
    pthread_t thread;
    VkResult res;
    double at;
    int status;

    if (!create_dev(LIMIT_CHUNKS, true, &d)) return 2;
    clock_gettime(CLOCK_MONOTONIC, &d.start);
    if (!submit(&d, false)) return 2;
    pipeline.d = late.d = &d;
    pthread_create(&thread, NULL, late_pipeline, &pipeline);
    pthread_create(&thread, NULL, late_submit, &late);
    res = wait_done(&d, HANG_LOST_MAX_SECONDS * 1000000000ull);
    at = seconds_since(&d.start);
    if (res == VK_TIMEOUT)
    {
        printf("vkhang: hang: the wait timed out at %.1f s: the device was not lost within %d s\n",
               at, HANG_LOST_MAX_SECONDS);
        status = 1;
    }
    else
    {
        printf("vkhang: hang: the wait returned %d at %.1f s\n", (int)res, at);
        status = res == VK_ERROR_DEVICE_LOST && at >= HANG_LOST_MIN_SECONDS &&
                         at < HANG_LOST_MAX_SECONDS
                     ? 0
                     : 4;
    }
    if (!status)
    {
        const bool pipeline_ok =
            late_call_ok(&pipeline, "the pipeline creation", VK_SUCCESS, at + LATE_PIPELINE_SECONDS);
        const bool submit_ok =
            late_call_ok(&late, "the submit", VK_ERROR_DEVICE_LOST, at + LATE_SUBMIT_SECONDS);

        if (!pipeline_ok || !submit_ok) status = 5;
    }
    fflush(stdout);
    _exit(status);
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkhang",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    bool hang;
    void *loader;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 3 || (strcmp(argv[2], "hang") && strcmp(argv[2], "held")))
    {
        printf("usage: %s <libvulkan.1.dylib> hang|held\n", argv[0]);
        return 2;
    }
    hang = !strcmp(argv[2], "hang");
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(hang ? HANG_WATCHDOG_SECONDS : HELD_WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkhang: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkhang: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkhang: the loader has no %s\n", #name);                                           \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!pick_physical()) return 2;
    return hang ? run_hang() : run_held();
}
