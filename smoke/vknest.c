/*
 * vknest <libvulkan.1.dylib>: check that compute shaders with 300 nested ifs
 * get a pipeline and compute what the same steps on the CPU do (#476).
 *
 *   ifs    300 ifs, each with code before and after the next one.
 *   loops  a loop around 150 such ifs, around a loop, around 150 more, with a
 *          break and a continue of the inner loop in the innermost one.
 *
 * Metal's compiler rejects more than 256 nested braces, so KosmicKrisp has to
 * cut the ifs into pieces that run one after the other. The shaders are built
 * here because their SPIR-V has about 5000 instructions.
 *
 * Each wait for the work gives up after 5 s, and a watchdog ends the program
 * after 20 s: Metal's compiler takes most of the time. The program always ends
 * with _exit, without vkDestroyDevice or destructors.
 *
 * Prints one line per shader. Exits with 2 when it cannot run (a failed setup
 * or submit) or its watchdog fires, else with 1 when a wait timed out or the
 * device was lost, 3 when a shader got no pipeline or wrote a wrong value, 0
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

#define WAIT_NS 5000000000ull
#define WATCHDOG_SECONDS 20
#define GROUP_SIZE 32
#define INVOCATIONS 1024
#define DEPTH 300
#define ROUNDS 3 /* of each loop */
#define MAX_WORDS 65536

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

static VkInstance instance;
static VkPhysicalDevice physical;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkBuffer buffer;
static uint32_t *results;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vknest: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vknest: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* SPIR-V's numbers for what the shaders use. */
enum
{
    OP_MEMORY_MODEL = 14,
    OP_ENTRY_POINT = 15,
    OP_EXECUTION_MODE = 16,
    OP_CAPABILITY = 17,
    OP_TYPE_VOID = 19,
    OP_TYPE_BOOL = 20,
    OP_TYPE_INT = 21,
    OP_TYPE_VECTOR = 23,
    OP_TYPE_RUNTIME_ARRAY = 29,
    OP_TYPE_STRUCT = 30,
    OP_TYPE_POINTER = 32,
    OP_TYPE_FUNCTION = 33,
    OP_CONSTANT = 43,
    OP_FUNCTION = 54,
    OP_FUNCTION_END = 56,
    OP_VARIABLE = 59,
    OP_LOAD = 61,
    OP_STORE = 62,
    OP_ACCESS_CHAIN = 65,
    OP_DECORATE = 71,
    OP_MEMBER_DECORATE = 72,
    OP_IADD = 128,
    OP_IMUL = 132,
    OP_UMOD = 137,
    OP_IEQUAL = 170,
    OP_UGREATER = 172,
    OP_ULESS = 176,
    OP_XOR = 198,
    OP_LOOP_MERGE = 246,
    OP_SELECTION_MERGE = 247,
    OP_LABEL = 248,
    OP_BRANCH = 249,
    OP_BRANCH_CONDITIONAL = 250,
    OP_RETURN = 253,
};

enum
{
    STORAGE_INPUT = 1,
    STORAGE_FUNCTION = 7,
    STORAGE_BUFFER = 12,
};

/* The ids every shader has; CONSTANTS + n is the constant n. */
enum
{
    NO_ID,
    MAIN,
    VOID,
    MAIN_TYPE,
    BOOL,
    UINT,
    UINT3,
    WORD_ARRAY,
    BLOCK,
    INPUT_POINTER,
    BLOCK_POINTER,
    WORD_POINTER,
    LOCAL_POINTER,
    INVOCATION,
    WORDS,
    VALUE,
    OUTER,
    INNER,
    CONSTANTS,
    FIRST_FREE = CONSTANTS + DEPTH + 1
};

static uint32_t code[MAX_WORDS], words, last_id;

#define OP(op, ...)                                                                                \
    emit(op, (const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }) / 4)

static void emit(uint32_t op, const uint32_t *operands, uint32_t count)
{
    if (words + count + 1 > MAX_WORDS)
    {
        printf("vknest: the shader is larger than expected\n");
        _exit(2);
    }
    code[words++] = (count + 1) << 16 | op;
    memcpy(&code[words], operands, count * 4);
    words += count;
}

static uint32_t constant(uint32_t value)
{
    return CONSTANTS + value;
}

/* Emits "<a> op <b>" and returns its id. */
static uint32_t binary(uint32_t op, uint32_t type, uint32_t a, uint32_t b)
{
    OP(op, type, ++last_id, a, b);
    return last_id;
}

static uint32_t load(uint32_t variable)
{
    OP(OP_LOAD, UINT, ++last_id, variable);
    return last_id;
}

/* value = (value * <factor> + <term>) ^ <flip> */
static void emit_step(uint32_t factor, uint32_t term, uint32_t flip)
{
    uint32_t value = binary(OP_IMUL, UINT, load(VALUE), constant(factor));

    value = binary(OP_IADD, UINT, value, constant(term));
    OP(OP_STORE, VALUE, binary(OP_XOR, UINT, value, constant(flip)));
}

static uint32_t step(uint32_t value, uint32_t factor, uint32_t term, uint32_t flip)
{
    return (value * factor + term) ^ flip;
}

/* if (value % 7 == <remainder>) goto target; */
static void emit_exit(uint32_t remainder, uint32_t target)
{
    uint32_t is = binary(OP_IEQUAL, BOOL, binary(OP_UMOD, UINT, load(VALUE), constant(7)),
                         constant(remainder));
    uint32_t taken = ++last_id, merge = ++last_id;

    OP(OP_SELECTION_MERGE, merge, 0);
    OP(OP_BRANCH_CONDITIONAL, is, taken, merge);
    OP(OP_LABEL, taken);
    OP(OP_BRANCH, target);
    OP(OP_LABEL, merge);
}

/* Emits the ifs from <level> to <end>, around <innermost>. */
static void emit_ifs(uint32_t invocation, uint32_t level, uint32_t end,
                     void (*innermost)(uint32_t invocation, uint32_t loop_next, uint32_t loop_end),
                     uint32_t loop_next, uint32_t loop_end)
{
    uint32_t inside, merge, runs;

    if (level == end)
    {
        if (innermost) innermost(invocation, loop_next, loop_end);
        return;
    }
    runs = binary(OP_UGREATER, BOOL, invocation, constant(level));
    inside = ++last_id;
    merge = ++last_id;
    OP(OP_SELECTION_MERGE, merge, 0);
    OP(OP_BRANCH_CONDITIONAL, runs, inside, merge);
    OP(OP_LABEL, inside);
    emit_step(5, level, 1);
    emit_ifs(invocation, level + 1, end, innermost, loop_next, loop_end);
    emit_step(3, level, 2);
    OP(OP_BRANCH, merge);
    OP(OP_LABEL, merge);
}

/* for (counter = 0; counter < ROUNDS; counter++) with the ifs as its body. */
static void emit_loop(uint32_t counter, uint32_t invocation, uint32_t level, uint32_t end,
                      void (*innermost)(uint32_t, uint32_t, uint32_t))
{
    uint32_t header = ++last_id, test = ++last_id, body = ++last_id, next = ++last_id,
             merge = ++last_id;

    OP(OP_STORE, counter, constant(0));
    OP(OP_BRANCH, header);
    OP(OP_LABEL, header);
    OP(OP_LOOP_MERGE, merge, next, 0);
    OP(OP_BRANCH, test);
    OP(OP_LABEL, test);
    OP(OP_BRANCH_CONDITIONAL, binary(OP_ULESS, BOOL, load(counter), constant(ROUNDS)), body, merge);
    OP(OP_LABEL, body);
    emit_ifs(invocation, level, end, innermost, next, merge);
    OP(OP_BRANCH, next);
    OP(OP_LABEL, next);
    OP(OP_STORE, counter, binary(OP_IADD, UINT, load(counter), constant(1)));
    OP(OP_BRANCH, header);
    OP(OP_LABEL, merge);
}

static void emit_exits(uint32_t invocation, uint32_t loop_next, uint32_t loop_end)
{
    (void)invocation;
    emit_exit(1, loop_end);
    emit_exit(2, loop_next);
}

static void emit_inner_loop(uint32_t invocation, uint32_t loop_next, uint32_t loop_end)
{
    (void)loop_next;
    (void)loop_end;
    emit_loop(INNER, invocation, DEPTH / 2, DEPTH, emit_exits);
}

static void build_shader(bool loops)
{
    static const uint32_t header[] = { 0x07230203, 0x00010300, 0, 0, 0 };
    uint32_t id, index, invocation, pointer, i;

    memcpy(code, header, sizeof(header));
    words = sizeof(header) / 4;
    last_id = FIRST_FREE;
    OP(OP_CAPABILITY, 1);
    OP(OP_MEMORY_MODEL, 0, 1);
    OP(OP_ENTRY_POINT, 5, MAIN, 0x6e69616d /* "main" */, 0, INVOCATION);
    OP(OP_EXECUTION_MODE, MAIN, 17, GROUP_SIZE, 1, 1);
    OP(OP_DECORATE, INVOCATION, 11, 28);  /* BuiltIn GlobalInvocationId */
    OP(OP_DECORATE, WORD_ARRAY, 6, 4);    /* ArrayStride */
    OP(OP_DECORATE, BLOCK, 2);            /* Block */
    OP(OP_MEMBER_DECORATE, BLOCK, 0, 35, 0); /* Offset */
    OP(OP_DECORATE, WORDS, 34, 0);        /* DescriptorSet */
    OP(OP_DECORATE, WORDS, 33, 0);        /* Binding */
    OP(OP_TYPE_VOID, VOID);
    OP(OP_TYPE_FUNCTION, MAIN_TYPE, VOID);
    OP(OP_TYPE_BOOL, BOOL);
    OP(OP_TYPE_INT, UINT, 32, 0);
    OP(OP_TYPE_VECTOR, UINT3, UINT, 3);
    OP(OP_TYPE_RUNTIME_ARRAY, WORD_ARRAY, UINT);
    OP(OP_TYPE_STRUCT, BLOCK, WORD_ARRAY);
    OP(OP_TYPE_POINTER, INPUT_POINTER, STORAGE_INPUT, UINT3);
    OP(OP_TYPE_POINTER, BLOCK_POINTER, STORAGE_BUFFER, BLOCK);
    OP(OP_TYPE_POINTER, WORD_POINTER, STORAGE_BUFFER, UINT);
    OP(OP_TYPE_POINTER, LOCAL_POINTER, STORAGE_FUNCTION, UINT);
    for (i = 0; i <= DEPTH; i++) OP(OP_CONSTANT, UINT, constant(i), i);
    OP(OP_VARIABLE, INPUT_POINTER, INVOCATION, STORAGE_INPUT);
    OP(OP_VARIABLE, BLOCK_POINTER, WORDS, STORAGE_BUFFER);
    OP(OP_FUNCTION, VOID, MAIN, 0, MAIN_TYPE);
    OP(OP_LABEL, ++last_id);
    OP(OP_VARIABLE, LOCAL_POINTER, VALUE, STORAGE_FUNCTION);
    OP(OP_VARIABLE, LOCAL_POINTER, OUTER, STORAGE_FUNCTION);
    OP(OP_VARIABLE, LOCAL_POINTER, INNER, STORAGE_FUNCTION);
    OP(OP_LOAD, UINT3, ++last_id, INVOCATION);
    id = last_id;
    OP(81 /* OpCompositeExtract */, UINT, ++last_id, id, 0);
    index = last_id;
    invocation = binary(OP_UMOD, UINT, index, constant(DEPTH));
    invocation = binary(OP_IADD, UINT, invocation, constant(1));
    OP(OP_STORE, VALUE, index);
    if (loops)
        emit_loop(OUTER, invocation, 0, DEPTH / 2, emit_inner_loop);
    else
        emit_ifs(invocation, 0, DEPTH, NULL, 0, 0);
    OP(OP_ACCESS_CHAIN, WORD_POINTER, ++last_id, WORDS, constant(0), index);
    pointer = last_id;
    OP(OP_STORE, pointer, load(VALUE));
    emit(OP_RETURN, NULL, 0);
    emit(OP_FUNCTION_END, NULL, 0);
    code[3] = last_id + 1;
}

/* What the ifs from <level> to <end> make of <value>, with nothing inside. */
static uint32_t ifs(uint32_t value, uint32_t invocation, uint32_t level, uint32_t end)
{
    if (level == end || invocation <= level) return value;
    value = step(value, 5, level, 1);
    return step(ifs(value, invocation, level + 1, end), 3, level, 2);
}

/* The inner loop: only an invocation that enters every if gets to the exits. */
static uint32_t inner_loop(uint32_t value, uint32_t invocation)
{
    uint32_t round, level;

    for (round = 0; round < ROUNDS; round++)
    {
        if (invocation < DEPTH)
        {
            value = ifs(value, invocation, DEPTH / 2, DEPTH);
            continue;
        }
        for (level = DEPTH / 2; level < DEPTH; level++) value = step(value, 5, level, 1);
        if (value % 7 == 1) break;
        if (value % 7 == 2) continue;
        while (level-- > DEPTH / 2) value = step(value, 3, level, 2);
    }
    return value;
}

static uint32_t expected(bool loops, uint32_t index)
{
    uint32_t invocation = index % DEPTH + 1, value = index, round, level;

    if (!loops) return ifs(value, invocation, 0, DEPTH);
    for (round = 0; round < ROUNDS; round++)
    {
        for (level = 0; level < DEPTH / 2 && invocation > level; level++)
            value = step(value, 5, level, 1);
        if (level == DEPTH / 2) value = inner_loop(value, invocation);
        while (level-- > 0) value = step(value, 3, level, 2);
    }
    return value;
}

/* Picks the first device and a queue family with compute. */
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
        printf("vknest: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vknest: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    while (queue_family < count && !(families[queue_family].queueFlags & VK_QUEUE_COMPUTE_BIT))
        queue_family++;
    if (queue_family == count)
    {
        printf("vknest: no queue family with compute\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

/* Creates the buffer for the results, host-visible, coherent and mapped. */
static bool create_buffer(void)
{
    const VkMemoryPropertyFlags want =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = INVOCATIONS * sizeof(uint32_t),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    void *map;
    uint32_t i;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (i = 0; i < types.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) && (types.memoryTypes[i].propertyFlags & want) == want)
            break;
    if (i == types.memoryTypeCount)
    {
        printf("vknest: no memory type with flags %#x in %#x\n", want, req.memoryTypeBits);
        return false;
    }
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = i;
    if (!ok(vkAllocateMemory(device, &alloc, NULL, &memory), "vkAllocateMemory") ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &map), "vkMapMemory"))
        return false;
    results = map;
    return true;
}

static bool create_layout(VkPipelineLayout *layout, VkDescriptorSet *set)
{
    VkDescriptorSetLayoutBinding binding = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                             VK_SHADER_STAGE_COMPUTE_BIT, NULL };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding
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
    VkDescriptorBufferInfo info = { buffer, 0, VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &info };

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
        printf("vknest: the work did not end: the wait returned %d\n", (int)res);
        return 1;
    }
    return ok(res, "vkWaitForFences") ? 0 : 2;
}

/* Runs one shader. Returns the program's exit status for it. */
static int check(bool loops, VkPipelineLayout layout, VkDescriptorSet set)
{
    const char *name = loops ? "loops" : "ifs";
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .pCode = code };
    VkComputePipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
        .layout = layout,
    };
    VkPipeline pipeline;
    uint32_t wrong = 0, i;
    int status;

    build_shader(loops);
    module_info.codeSize = words * sizeof(uint32_t);
    if (!ok(vkCreateShaderModule(device, &module_info, NULL, &pipeline_info.stage.module),
            "vkCreateShaderModule"))
        return 2;
    if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline),
            "vkCreateComputePipelines"))
    {
        printf("vknest: %s: no pipeline\n", name);
        return 3;
    }
    memset(results, 0xee, INVOCATIONS * sizeof(uint32_t));
    if ((status = dispatch(pipeline, layout, set))) return status;
    for (i = 0; i < INVOCATIONS; i++) wrong += results[i] != expected(loops, i);
    printf("vknest: %s: %u of %d values wrong\n", name, wrong, INVOCATIONS);
    return wrong ? 3 : 0;
}

static int run(void)
{
    VkPipelineLayout layout;
    VkDescriptorSet set;
    int status, result;

    if (!create_device() || !create_buffer() || !create_layout(&layout, &set)) return 2;
    result = check(false, layout, set);
    if (result == 1 || result == 2) return result;
    status = check(true, layout, set);
    return status ? status : result;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vknest",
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
        printf("vknest: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vknest: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vknest: the loader has no %s\n", #name);                                           \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    status = run();
    fflush(stdout);
    _exit(status);
}
