/*
 * vkoffset <libvulkan.1.dylib> plain|robust|texel: check that a compute shader's
 * accesses land at the right place when their 32-bit offset comes from a
 * selection with a subtraction on one side (#441). A pipeline each of
 * vkoffset.comp reads a constant table, reads a storage buffer, writes one
 * and counts atomically in one, and counts in and reads one through its
 * address, also with a second index in it, and reads a coherent vector of
 * which it uses the last component, all with that index. With robust
 * buffers one more loads a coherent vector whose later components pass 4 GiB,
 * which has to give 0 and not the words at the buffer's start (#170).
 *
 *   plain   the device has no robustness feature on.
 *   robust  the device has robustBufferAccess2 on, as vkd3d-proton's, so
 *           KosmicKrisp checks each buffer access against its bound.
 *   texel   the same device, with vkoffset-texel.comp instead: it reads,
 *           fetches, stores to and counts in a texel buffer, inside and up to
 *           16 texels before and after the view. Only the accesses inside may
 *           reach the buffer, and a load outside has to return 0 (#507).
 *
 * Metal's compiler (macOS 27.3) keeps the bits a 32-bit shift drops when the
 * result is widened into an address, so a wrapped subtraction in the index
 * moves the access 16 GiB up: a load returns 0, a store and an atomic do
 * nothing. KosmicKrisp avoids the pattern with its workaround 22;
 * MESA_KK_DISABLE_WORKAROUNDS=22 brings it back and has to fail here.
 *
 * Metal lets a texel buffer start at multiples of 16 bytes only. KosmicKrisp
 * starts it before a view that begins elsewhere and adds the distance to the
 * index, which must not wrap for an index below 2^32. So the texel case uses a
 * view at each of the four words of 16 bytes.
 *
 * The work takes well under a second; each wait for it gives up after 5 s,
 * and a watchdog ends the program after 7 s. The program always ends with
 * _exit, without vkDestroyDevice or destructors.
 *
 * Prints one line per kind of access. Exits with 2 when it cannot run (a
 * missing feature, a failed setup or submit) or its watchdog fires, else
 * with 1 when a wait timed out or the device was lost, 3 when an access went
 * wrong, 0 otherwise. Build it against the Vulkan headers (-I) the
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

#include "vkoffset-texel.comp.h"
#include "vkoffset.comp.h"

#define WAIT_NS 5000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 7
#define GROUP_SIZE 32 /* local_size_x of vkoffset.comp */
#define INVOCATIONS 1024
#define WORDS 264
#define ROW_WORDS 4 /* the words of a row of vkoffset.comp's RowArray */
#define STEP_WORDS 3 /* the words the nested access's second index steps over */
#define TEXELS 32 /* the texels of the texel case's view */
#define OUTSIDE 16 /* the texels before and after the view it aims at */
#define VIEW_WORD 64 /* the word its first view starts at */
#define VIEWS 4 /* the words of the 16 bytes Metal aligns a texel buffer to */
#define MAX_BINDINGS 4
#define MAX_ACCESSES 7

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
    X(vkGetBufferDeviceAddress)                                                                    \
    X(vkCreateBufferView)                                                                          \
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
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The bindings of vkoffset.comp. vkoffset-texel.comp has two views of the
 * words instead of them. */
enum
{
    INPUTS,
    RESULTS,
    WORDS_BUFFER,
    BUFFERS
};

/* The values of ACCESS in vkoffset.comp. */
enum
{
    TABLE_LOAD,
    BUFFER_LOAD,
    BUFFER_STORE,
    BUFFER_ATOMIC,
    ADDRESS_ATOMIC,
    ADDRESS_ROW_LOAD,
    ADDRESS_NESTED_LOAD,
    WRAPPED_LOAD, /* out of bounds, so with robust buffers only */
    LAST_COMPONENT_LOAD,
    ACCESSES
};

static const char *const access_names[ACCESSES] = {
    "constant table load",   "storage buffer load",      "storage buffer store",
    "storage buffer atomic", "atomic through an address", "row load through an address",
    "nested load through an address", "vector load past 4 GiB", "load of a vector's last component"
};

/* The values of ACCESS in vkoffset-texel.comp. */
enum
{
    TEXEL_LOAD,
    TEXEL_FETCH,
    TEXEL_STORE,
    TEXEL_ATOMIC,
    TEXEL_ACCESSES
};

static const char *const texel_access_names[TEXEL_ACCESSES] = {
    "storage texel buffer load", "uniform texel buffer fetch", "storage texel buffer store",
    "storage texel buffer atomic"
};

/* The Input structure of vkoffset.comp. That of vkoffset-texel.comp has the
 * index in symbol. */
struct input
{
    uint32_t symbol, second;
};

/* A shader with a pipeline per access. */
struct program
{
    const uint32_t *code;
    size_t size;
    uint32_t accesses, binding_count;
    VkDescriptorType types[MAX_BINDINGS];
};

static const struct program offset_program = {
    vkoffset_comp,
    sizeof(vkoffset_comp),
    ACCESSES,
    3,
    { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      VK_DESCRIPTOR_TYPE_STORAGE_BUFFER },
};

static const struct program texel_program = {
    vkoffset_texel_comp,
    sizeof(vkoffset_texel_comp),
    TEXEL_ACCESSES,
    4,
    { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER },
};

static const VkDeviceSize sizes[BUFFERS] = {
    [INPUTS] = INVOCATIONS * sizeof(struct input),
    [RESULTS] = INVOCATIONS * sizeof(uint32_t),
    [WORDS_BUFFER] = WORDS * sizeof(uint32_t),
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
    printf("vkoffset: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkoffset: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* The value of word <i> in the table and in the buffer the load reads. */
static uint32_t word(uint32_t i)
{
    return i * 0x00030005u + 0x00010001u;
}

/* An invocation's input: every second one takes the side that does not
 * subtract. */
static struct input input(uint32_t i)
{
    return (struct input){ i % 2 ? i % 30 : i % 287, i % 2 };
}

/* The index r of vkoffset.comp. */
static uint32_t index_of(uint32_t i)
{
    struct input in = input(i);

    return in.second ? in.symbol : (in.symbol > 255 ? in.symbol : 255) - 223;
}

/* Picks the first device and a queue family with compute, and creates the
 * device, with robust buffer access when <robust>. */
static bool create_device(bool robust)
{
    static const char *const extension = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceRobustness2FeaturesEXT robustness = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT
    };
    VkPhysicalDeviceBufferDeviceAddressFeatures address = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, .pNext = &robustness
    };
    VkPhysicalDeviceScalarBlockLayoutFeatures scalar = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES, .pNext = &address
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &scalar };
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
        printf("vkoffset: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkoffset: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (robust && !robustness.robustBufferAccess2)
    {
        printf("vkoffset: the device lacks robustBufferAccess2\n");
        return false;
    }
    if (!address.bufferDeviceAddress || !features.features.shaderInt64 || !scalar.scalarBlockLayout)
    {
        printf("vkoffset: the device lacks bufferDeviceAddress, shaderInt64 or scalarBlockLayout\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) break;
    if (i == count)
    {
        printf("vkoffset: no queue family with compute\n");
        return false;
    }
    queue_family = i;
    queue_info.queueFamilyIndex = i;

    memset(&features.features, 0, sizeof(features.features));
    features.features.shaderInt64 = VK_TRUE;
    address.bufferDeviceAddressCaptureReplay = VK_FALSE;
    address.bufferDeviceAddressMultiDevice = VK_FALSE;
    address.pNext = robust ? &robustness : NULL;
    device_info.pNext = &features;
    if (robust)
    {
        features.features.robustBufferAccess = VK_TRUE;
        robustness.robustImageAccess2 = VK_FALSE;
        robustness.nullDescriptor = VK_FALSE;
        device_info.enabledExtensionCount = 1;
        device_info.ppEnabledExtensionNames = &extension;
    }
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
                                .size = sizes[which],
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                                         VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                                         VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateFlagsInfo flags = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                        .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .pNext = &flags };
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
        printf("vkoffset: no memory type with flags %#x in %#x\n", want, req.memoryTypeBits);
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

/* A pipeline of <program> per access, their layout and a set with every
 * buffer, and with <view> where the program has a view of the words. */
static bool create_pipelines(const struct program *program, const VkBufferView *view,
                             VkPipeline *pipelines, VkPipelineLayout *layout, VkDescriptorSet *set)
{
    static const VkSpecializationMapEntry entry = { 0, 0, sizeof(uint32_t) };
    VkDescriptorPoolSize pool_sizes[MAX_BINDINGS];
    VkDescriptorSetLayoutBinding bindings[MAX_BINDINGS];
    VkDescriptorBufferInfo info = { .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .pBufferInfo = &info,
                                   .pTexelBufferView = view };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = program->binding_count,
        .pBindings = bindings
    };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = program->binding_count,
                                             .pPoolSizes = pool_sizes };
    VkDescriptorSetAllocateInfo set_alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                              .descriptorSetCount = 1 };
    VkPushConstantRange constants = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VkDeviceAddress) };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &constants };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = program->size,
                                             .pCode = program->code };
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

    for (i = 0; i < program->binding_count; i++)
    {
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, program->types[i], 1,
                                                      VK_SHADER_STAGE_COMPUTE_BIT, NULL };
        pool_sizes[i] = (VkDescriptorPoolSize){ program->types[i], 1 };
    }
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
    for (i = 0; i < program->binding_count; i++)
    {
        info.buffer = buffers[i < BUFFERS ? i : WORDS_BUFFER];
        write.dstBinding = i;
        write.descriptorType = program->types[i];
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
    pipeline_info.layout = *layout;
    pipeline_info.stage.pSpecializationInfo = &specialization;
    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return false;
    for (i = 0; i < program->accesses; i++)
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
    VkBufferDeviceAddressInfo words_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                                             .buffer = buffers[WORDS_BUFFER] };
    VkDeviceAddress words = vkGetBufferDeviceAddress(device, &words_info);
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
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(words), &words);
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
        printf("vkoffset: the work did not end: the wait returned %d\n", (int)res);
        return 1;
    }
    return ok(res, "vkWaitForFences") ? 0 : 2;
}

/* Whether <access> reads the words, which then hold word(). */
static bool reads_words(uint32_t access)
{
    return access == BUFFER_LOAD || access == ADDRESS_ROW_LOAD || access == ADDRESS_NESTED_LOAD ||
           access == WRAPPED_LOAD || access == LAST_COMPONENT_LOAD;
}

/* The wrong values <access> left, compared with those computed here. */
static uint32_t count_wrong(uint32_t access)
{
    const uint32_t *results = maps[RESULTS], *words = maps[WORDS_BUFFER];
    uint32_t uses[WORDS] = { 0 }, wrong = 0, i;

    if (access == WRAPPED_LOAD)
    {
        for (i = 0; i < INVOCATIONS; i++) wrong += results[i] != 0;
        return wrong;
    }
    if (access == TABLE_LOAD || reads_words(access))
    {
        for (i = 0; i < INVOCATIONS; i++)
        {
            uint32_t at = index_of(i);

            if (access == ADDRESS_ROW_LOAD || access == ADDRESS_NESTED_LOAD ||
                access == LAST_COMPONENT_LOAD)
                at *= ROW_WORDS;
            if (access == LAST_COMPONENT_LOAD) at += ROW_WORDS - 1;
            if (access == ADDRESS_NESTED_LOAD) at += input(i).symbol % 4 * STEP_WORDS;
            wrong += results[i] != word(at);
        }
        return wrong;
    }
    for (i = 0; i < INVOCATIONS; i++) uses[index_of(i)]++;
    for (i = 0; i < WORDS; i++)
        wrong += words[i] != (access == BUFFER_STORE ? uses[i] != 0 : uses[i]);
    return wrong;
}

/* The index an invocation of the texel case accesses the view at. */
static int32_t texel_index(uint32_t i)
{
    return (int32_t)(i % (TEXELS + 2 * OUTSIDE)) - OUTSIDE;
}

/* The wrong values <access> left with a view that starts at word <first>, and
 * the index of the first of them in <example>. */
static uint32_t count_wrong_texels(uint32_t access, uint32_t first, int32_t *example)
{
    const uint32_t *results = maps[RESULTS], *words = maps[WORDS_BUFFER];
    uint32_t wrong = 0, i;

    for (i = 0; i < INVOCATIONS && access <= TEXEL_FETCH; i++)
    {
        int32_t index = texel_index(i);
        bool inside = index >= 0 && index < TEXELS;

        if (results[i] != (inside ? word(first + index) : 0) && !wrong++) *example = index;
    }
    for (i = 0; i < WORDS; i++)
    {
        bool inside = i >= first && i < first + TEXELS;
        uint32_t want = word(i);

        if (inside && access == TEXEL_STORE) want = i - first;
        if (inside && access == TEXEL_ATOMIC) want += INVOCATIONS / (TEXELS + 2 * OUTSIDE);
        if (words[i] != want && !wrong++) *example = (int32_t)(i - first);
    }
    return wrong;
}

static int run_texels(void)
{
    uint32_t *words = maps[WORDS_BUFFER], access, wrong, v, i;
    struct input *inputs = maps[INPUTS];
    int status, result = 0;

    for (i = 0; i < INVOCATIONS; i++) inputs[i] = (struct input){ (uint32_t)texel_index(i), 0 };
    for (v = 0; v < VIEWS; v++)
    {
        const uint32_t first = VIEW_WORD + v;
        VkBufferViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
                                             .buffer = buffers[WORDS_BUFFER],
                                             .format = VK_FORMAT_R32_UINT,
                                             .offset = first * sizeof(uint32_t),
                                             .range = TEXELS * sizeof(uint32_t) };
        VkPipeline pipelines[MAX_ACCESSES];
        VkPipelineLayout layout;
        VkDescriptorSet set;
        VkBufferView view;

        if (!ok(vkCreateBufferView(device, &view_info, NULL, &view), "vkCreateBufferView") ||
            !create_pipelines(&texel_program, &view, pipelines, &layout, &set))
            return 2;
        for (access = 0; access < TEXEL_ACCESSES; access++)
        {
            int32_t example = 0;

            memset(maps[RESULTS], 0xff, sizes[RESULTS]);
            for (i = 0; i < WORDS; i++) words[i] = word(i);
            if ((status = dispatch(pipelines[access], layout, set))) return status;
            wrong = count_wrong_texels(access, first, &example);
            printf("vkoffset: texel: %s, view at byte %u: %u wrong", texel_access_names[access],
                   (unsigned int)view_info.offset, wrong);
            if (wrong) printf(", the first at index %d", example);
            printf("\n");
            if (wrong) result = 3;
        }
    }
    return result;
}

static int run(const char *mode)
{
    VkPipeline pipelines[MAX_ACCESSES];
    VkPipelineLayout layout;
    VkDescriptorSet set;
    struct input *inputs;
    uint32_t *words, access, wrong, i;
    int status, result = 0;

    if (!create_device(strcmp(mode, "plain"))) return 2;
    for (i = 0; i < BUFFERS; i++)
        if (!create_buffer(i)) return 2;
    if (!strcmp(mode, "texel")) return run_texels();
    if (!create_pipelines(&offset_program, NULL, pipelines, &layout, &set)) return 2;
    inputs = maps[INPUTS];
    words = maps[WORDS_BUFFER];
    for (i = 0; i < INVOCATIONS; i++) inputs[i] = input(i);
    for (access = 0; access < ACCESSES; access++)
    {
        if (access == WRAPPED_LOAD && strcmp(mode, "robust")) continue;
        /* Not 0, which the load past 4 GiB has to store. */
        memset(maps[RESULTS], 0xff, sizes[RESULTS]);
        for (i = 0; i < WORDS; i++) words[i] = reads_words(access) ? word(i) : 0;
        if ((status = dispatch(pipelines[access], layout, set))) return status;
        wrong = count_wrong(access);
        printf("vkoffset: %s: %s: %u wrong\n", mode, access_names[access], wrong);
        if (wrong) result = 3;
    }
    return result;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkoffset",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    struct sigaction action = { .sa_handler = watchdog };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    void *loader;
    int status;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 3 || (strcmp(argv[2], "plain") && strcmp(argv[2], "robust") &&
                      strcmp(argv[2], "texel")))
    {
        printf("usage: %s <libvulkan.1.dylib> plain|robust|texel\n", argv[0]);
        return 2;
    }
    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkoffset: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkoffset: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkoffset: the loader has no %s\n", #name);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    status = run(argv[2]);
    fflush(stdout);
    _exit(status);
}
