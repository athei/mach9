/*
 * vkmsltext <libvulkan.1.dylib>: check that KosmicKrisp keeps a render
 * pipeline's MSL text once and compressed, and its pipeline cache data small.
 * KosmicKrisp translates each shader to MSL text and keeps it as long as the
 * pipeline, for vkGetPipelineCacheData, and with it the fragment shader's NIR,
 * from which it writes the text of the statistics pipeline at the first draw
 * under a fragment shader invocations query.
 * vkd3d-proton keeps a game's pipelines for as long as the game keeps its
 * PSOs, so text kept in a buffer of twice its length, or copied into the
 * vertex shader as well as kept by the fragment shader, added up to
 * gigabytes (mach9 #311). A game that warms up
 * tens of thousands of pipelines into one pipeline cache ran out of memory
 * with the text kept uncompressed, and its cache data held the NIR of every
 * stage as well (mach9 #368).
 *
 * Run with MESA_KK_DEBUG=msl and MESA_LOG_FILE set: KosmicKrisp then writes
 * every MSL text it makes into that file, and the program reads the file's
 * size. After one pipeline of each kind, it creates SETS pipelines with
 * small fragment shaders and then SETS with large ones, whose MSL text is
 * about 144 KiB, without a pipeline cache, as vkd3d-proton creates them. That
 * has to log one large text per pipeline: a game creates its pipelines on a
 * device with pipelineStatisticsQuery and hardly ever has such a query, so a
 * text for it at create is time lost. The growth of malloc_zone_statistics'
 * size_in_use over all zones once a set is compiled, the large set's less the
 * small set's, over the same difference of the log's growth, is how many
 * bytes the large pipelines keep per byte of their extra text; at MAX_RATIO
 * or more the check fails.
 * The vertex shader of both is that of smoke/vkslowfs.vert. The fragment
 * shaders are built here as SPIR-V: a hash of the pixel of LARGE_STEPS or
 * SMALL_STEPS steps, written to an R32_UINT target. Each pipeline of a set
 * hashes with a multiplier of its own: KosmicKrisp shares the shaders of equal
 * pipelines that are alive at the same time.
 *
 * Then both readers of the text have to work: one large pipeline draws a
 * SIZE x SIZE target, once plainly and once under a fragment shader
 * invocations query, which runs the statistics pipeline; and a large pipeline
 * created with a pipeline cache is created again from a second cache made
 * from vkGetPipelineCacheData of the first and draws the same two ways. Each
 * draw has to write the CPU's hash to every pixel, and each query has to count
 * every pixel. The cache data must not exceed MAX_CACHE_DATA, and the first
 * create from the second cache must succeed under
 * VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT: Mesa's Vulkan
 * runtime keeps the stages' precompiled NIR out of the data, so it has to look
 * up the compiled shaders before it needs the NIR, and KosmicKrisp has to take
 * every stage's entry. A create without the flag would hide a refused entry:
 * it compiles the stage, puts it into the second cache, and its feedback
 * still says that the cache was hit.
 *
 * Prints a line per measurement and draw, and exits with 3 when a draw or a
 * query was wrong, else 1 when the large pipelines keep MAX_RATIO times their
 * extra text or more, creating them wrote more than one large text each, the
 * cache data exceeds MAX_CACHE_DATA or the pipeline from it needs compiling,
 * else 2 when it could not run, the log's texts not having the sizes above
 * included, 0 otherwise. A watchdog ends a run with no result within
 * WATCHDOG_SECONDS with 2. Build it against the Vulkan headers (-I) the
 * loader was built with.
 *
 * vkmsltext <libvulkan.1.dylib> count <N> [stats] measures instead what N
 * pipelines cost, as a game that warms up its pipelines into one pipeline
 * cache: N pipelines, each with a fragment shader of its own of COUNT_STEPS
 * steps, created into an empty cache, then the cache's data, then N again
 * from a second cache made from that data. It prints the time spent in
 * vkCreateGraphicsPipelines and the time from then until all pipelines are
 * compiled, the growth of the heap and of the physical footprint over each
 * half with them compiled, the size of the data and the warm half's cache
 * hits, and exits with 1 when a pipeline could not be created, a warm one
 * without compiling, or a warm one was no cache hit, else 2 when it could not
 * run, 0 otherwise. The device has pipelineStatisticsQuery only with stats.
 * The shaders differ from run to run, so the first half misses Metal's own
 * cache of compiled shaders as in a first launch; the second half runs in the
 * same process, where Metal keeps what it compiled, so its time is
 * KosmicKrisp's and the runtime's alone. It needs neither MESA_KK_DEBUG nor
 * MESA_LOG_FILE. The bundle does not run it.
 *
 * Both modes turn Mesa's disk cache off.
 */
#define _DARWIN_C_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "vkslowfs.vert.h"

#define SIZE 64
#define SETS 16
#define SMALL_STEPS 1u
#define LARGE_STEPS 340u
/* The window the large texts have to be in: above the 128 KiB a buffer that
 * doubles from 1 KiB passes, well below the next doubling. LARGE_STEPS puts
 * them near its middle, so a change to KosmicKrisp's MSL of a few percent
 * keeps them inside. */
#define TEXT_MIN (128u * 1024u)
#define TEXT_MAX (160u * 1024u)
/* Texts above this are the large shader's, below it the others'. */
#define TEXT_LARGE (64u * 1024u)
#define MAX_RATIO 0.5
/* The pipeline cache data of one large pipeline at most, in bytes */
#define MAX_CACHE_DATA (128u * 1024u)
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull
#define HASH_MULTIPLIER 0x9E3779B9u
/* The steps of the count mode's fragment shaders, and the most pipelines it
 * creates */
#define COUNT_STEPS 64u
#define COUNT_MAX 100000u
/* The count mode's watchdog: WATCHDOG_SECONDS and a second for this many
 * pipelines, about three times the slowest clean run */
#define COUNT_PIPELINES_PER_SECOND 10u

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkDestroyShaderModule)                                                                       \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreatePipelineCache)                                                                       \
    X(vkDestroyPipelineCache)                                                                      \
    X(vkGetPipelineCacheData)                                                                      \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkDestroyPipeline)                                                                           \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkResetCommandBuffer)                                                                        \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCreateQueryPool)                                                                           \
    X(vkResetQueryPool)                                                                            \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetScissor)                                                                             \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandPool command_pool;
static VkCommandBuffer cmd;
static VkFence fence;
static VkPipelineLayout pipeline_layout;
static VkShaderModule vert_module, small_module, large_module;
static VkQueryPool queries;
static VkImage target;
static VkImageView target_view;
static VkBuffer readback;
static uint32_t *readback_data;
static const char *log_path;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkmsltext: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] =
        "vkmsltext: COULD NOT RUN, no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static void start_watchdog(unsigned int seconds)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(seconds);
}

static uint32_t hash(uint32_t px, uint32_t py, uint32_t steps)
{
    uint32_t x = px + 1u, y = py + 1u, i;

    for (i = 0; i < steps; i++)
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        x += y;
        y = (y ^ x) * HASH_MULTIPLIER;
    }
    return x ^ y;
}

/* The SPIR-V of a fragment shader that writes hash(pixel, steps) to an
 * R32_UINT output at location 0, one SSA value per operation, so that the MSL
 * text grows with steps; with another multiplier than HASH_MULTIPLIER, a
 * shader of its own of the same size. The caller frees *code. */
enum
{
    ID_VOID = 1, ID_FN, ID_UINT, ID_FLOAT, ID_VEC4, ID_PTR_IN, ID_PTR_OUT,
    ID_C1, ID_C13, ID_C17, ID_C5, ID_CMUL, ID_FRAGCOORD, ID_COLOR, ID_MAIN, ID_LABEL,
    ID_FIRST_VALUE
};

static uint32_t *emit(uint32_t *p, uint32_t opcode, uint32_t count, const uint32_t *operands)
{
    uint32_t i;

    *p++ = (count + 1) << 16 | opcode;
    for (i = 0; i < count; i++) *p++ = operands[i];
    return p;
}

#define EMIT(p, opcode, ...)                                                                       \
    p = emit(p, opcode, sizeof((uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t),                    \
             (uint32_t[]){ __VA_ARGS__ })

static size_t build_fragment(uint32_t steps, uint32_t multiplier, uint32_t **code)
{
    uint32_t *words = malloc((256 + steps * 45) * sizeof(uint32_t)), *p = words;
    uint32_t next = ID_FIRST_VALUE, fc, fx, fy, ux, uy, x, y, t, i;

    if (!words) return 0;
    p += 5;
    EMIT(p, 17, 1);                                       /* OpCapability Shader */
    EMIT(p, 14, 0, 1);                                    /* OpMemoryModel Logical GLSL450 */
    EMIT(p, 15, 4, ID_MAIN, 0x6e69616d, 0, ID_FRAGCOORD, ID_COLOR); /* OpEntryPoint "main" */
    EMIT(p, 16, ID_MAIN, 7);                              /* OpExecutionMode OriginUpperLeft */
    EMIT(p, 71, ID_FRAGCOORD, 11, 15);                    /* OpDecorate BuiltIn FragCoord */
    EMIT(p, 71, ID_COLOR, 30, 0);                         /* OpDecorate Location 0 */
    EMIT(p, 19, ID_VOID);                                 /* OpTypeVoid */
    EMIT(p, 33, ID_FN, ID_VOID);                          /* OpTypeFunction */
    EMIT(p, 21, ID_UINT, 32, 0);                          /* OpTypeInt */
    EMIT(p, 22, ID_FLOAT, 32);                            /* OpTypeFloat */
    EMIT(p, 23, ID_VEC4, ID_FLOAT, 4);                    /* OpTypeVector */
    EMIT(p, 32, ID_PTR_IN, 1, ID_VEC4);                   /* OpTypePointer Input */
    EMIT(p, 32, ID_PTR_OUT, 3, ID_UINT);                  /* OpTypePointer Output */
    EMIT(p, 43, ID_UINT, ID_C1, 1);                       /* OpConstant */
    EMIT(p, 43, ID_UINT, ID_C13, 13);
    EMIT(p, 43, ID_UINT, ID_C17, 17);
    EMIT(p, 43, ID_UINT, ID_C5, 5);
    EMIT(p, 43, ID_UINT, ID_CMUL, multiplier);
    EMIT(p, 59, ID_PTR_IN, ID_FRAGCOORD, 1);              /* OpVariable Input */
    EMIT(p, 59, ID_PTR_OUT, ID_COLOR, 3);                 /* OpVariable Output */
    EMIT(p, 54, ID_VOID, ID_MAIN, 0, ID_FN);              /* OpFunction */
    EMIT(p, 248, ID_LABEL);                               /* OpLabel */
    fc = next++;
    EMIT(p, 61, ID_VEC4, fc, ID_FRAGCOORD);               /* OpLoad */
    fx = next++;
    EMIT(p, 81, ID_FLOAT, fx, fc, 0);                     /* OpCompositeExtract */
    fy = next++;
    EMIT(p, 81, ID_FLOAT, fy, fc, 1);
    ux = next++;
    EMIT(p, 109, ID_UINT, ux, fx);                        /* OpConvertFToU */
    uy = next++;
    EMIT(p, 109, ID_UINT, uy, fy);
    x = next++;
    EMIT(p, 128, ID_UINT, x, ux, ID_C1);                  /* OpIAdd */
    y = next++;
    EMIT(p, 128, ID_UINT, y, uy, ID_C1);
    for (i = 0; i < steps; i++)
    {
        /* OpShiftLeftLogical 196, OpShiftRightLogical 194, OpBitwiseXor 198,
         * OpIAdd 128, OpIMul 132 */
        t = next++;
        EMIT(p, 196, ID_UINT, t, x, ID_C13);
        EMIT(p, 198, ID_UINT, next, x, t);
        x = next++;
        t = next++;
        EMIT(p, 194, ID_UINT, t, x, ID_C17);
        EMIT(p, 198, ID_UINT, next, x, t);
        x = next++;
        t = next++;
        EMIT(p, 196, ID_UINT, t, x, ID_C5);
        EMIT(p, 198, ID_UINT, next, x, t);
        x = next++;
        EMIT(p, 128, ID_UINT, next, x, y);
        x = next++;
        t = next++;
        EMIT(p, 198, ID_UINT, t, y, x);
        EMIT(p, 132, ID_UINT, next, t, ID_CMUL);
        y = next++;
    }
    t = next++;
    EMIT(p, 198, ID_UINT, t, x, y);
    EMIT(p, 62, ID_COLOR, t);                             /* OpStore */
    EMIT(p, 253);                                         /* OpReturn */
    EMIT(p, 56);                                          /* OpFunctionEnd */
    words[0] = 0x07230203;
    words[1] = 0x00010000;
    words[2] = 0;
    words[3] = next;
    words[4] = 0;
    *code = words;
    return (size_t)(p - words) * sizeof(uint32_t);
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

static bool allocate(VkMemoryRequirements *req, VkMemoryPropertyFlags flags, VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = req->size };
    int type = find_memory_type(req->memoryTypeBits, flags);

    if (type < 0)
    {
        printf("vkmsltext: no memory type with %#x in %#x\n", flags, req->memoryTypeBits);
        return false;
    }
    alloc.memoryTypeIndex = (uint32_t)type;
    return ok(vkAllocateMemory(device, &alloc, NULL, memory), "vkAllocateMemory");
}

/* With stats, the device has pipelineStatisticsQuery. */
static bool create_device(bool stats)
{
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features13 };
    VkPhysicalDeviceVulkan13Features enable13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pipelineCreationCacheControl = VK_TRUE,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures enable = { .pipelineStatisticsQuery = stats };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enable13,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .pEnabledFeatures = &enable };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkmsltext: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    printf("vkmsltext: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    if (!features13.synchronization2 || !features13.dynamicRendering ||
        !features13.pipelineCreationCacheControl ||
        (stats && !features.features.pipelineStatisticsQuery))
    {
        printf("vkmsltext: the device lacks synchronization2, dynamicRendering, "
               "pipelineCreationCacheControl or pipelineStatisticsQuery\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (i == count)
    {
        printf("vkmsltext: no queue family with graphics\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* With stats, for a device with pipelineStatisticsQuery, the query pool too. */
static bool create_objects(bool stats)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkQueryPoolCreateInfo query_info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS,
        .queryCount = 1,
        .pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT
    };
    VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R32_UINT,
        .extent = { SIZE, SIZE, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED
    };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_R32_UINT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = SIZE * SIZE * sizeof(uint32_t),
                                       .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                       .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO
    };
    VkDeviceMemory image_memory, buffer_memory;
    VkMemoryRequirements req;
    uint32_t *small_code, *large_code;
    size_t small_size, large_size;
    bool created;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    cmd_info.commandPool = command_pool;
    if (!ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        (stats &&
         !ok(vkCreateQueryPool(device, &query_info, NULL, &queries), "vkCreateQueryPool")) ||
        !ok(vkCreateImage(device, &image_info, NULL, &target), "vkCreateImage"))
        return false;
    vkGetImageMemoryRequirements(device, target, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &image_memory) ||
        !ok(vkBindImageMemory(device, target, image_memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = target;
    if (!ok(vkCreateImageView(device, &view_info, NULL, &target_view), "vkCreateImageView") ||
        !ok(vkCreateBuffer(device, &buffer_info, NULL, &readback), "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(device, readback, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &buffer_memory) ||
        !ok(vkBindBufferMemory(device, readback, buffer_memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, buffer_memory, 0, VK_WHOLE_SIZE, 0, (void **)&readback_data),
            "vkMapMemory") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !create_module(vkslowfs_vert, sizeof(vkslowfs_vert), &vert_module))
        return false;
    small_size = build_fragment(SMALL_STEPS, HASH_MULTIPLIER, &small_code);
    large_size = build_fragment(LARGE_STEPS, HASH_MULTIPLIER, &large_code);
    if (!small_size || !large_size)
    {
        printf("vkmsltext: out of memory for the SPIR-V\n");
        return false;
    }
    created = create_module(small_code, small_size, &small_module) &&
              create_module(large_code, large_size, &large_module);
    free(small_code);
    free(large_code);
    return created;
}

static VkResult new_pipeline(VkShaderModule frag, VkPipelineCache cache,
                             VkPipelineCreateFlags flags, VkPipelineCreationFeedback *feedback,
                             VkPipeline *pipeline)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert_module,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = frag,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1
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
    VkPipelineColorBlendAttachmentState blend_attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment
    };
    VkDynamicState dynamic_states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamic_states
    };
    VkFormat format = VK_FORMAT_R32_UINT;
    VkPipelineCreationFeedbackCreateInfo feedback_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO,
        .pPipelineCreationFeedback = feedback
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .pNext = feedback ? &feedback_info : NULL,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .flags = flags,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex_input,
                                          .pInputAssemblyState = &input_assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = pipeline_layout };

    return vkCreateGraphicsPipelines(device, cache, 1, &info, NULL, pipeline);
}

static bool create_pipeline(VkShaderModule frag, VkPipelineCache cache,
                            VkPipelineCreationFeedback *feedback, VkPipeline *pipeline)
{
    return ok(new_pipeline(frag, cache, 0, feedback, pipeline), "vkCreateGraphicsPipelines");
}

static uint64_t heap_in_use(void)
{
    malloc_statistics_t stats;

    malloc_zone_statistics(NULL, &stats);
    return stats.size_in_use;
}

static bool log_size(uint64_t *size)
{
    struct stat st;

    if (stat(log_path, &st) != 0)
    {
        printf("vkmsltext: cannot stat MESA_LOG_FILE %s\n", log_path);
        return false;
    }
    *size = (uint64_t)st.st_size;
    return true;
}

/* Counts the MSL texts KosmicKrisp logged in [start, end) of the log and the
 * large ones among them, which have to be within [TEXT_MIN, TEXT_MAX]. Each
 * text starts with the comment nir_to_msl writes first. */
static bool check_texts(uint64_t start, uint64_t end, uint32_t *texts, uint32_t *large)
{
    static const char marker[] = "// Generated by Mesa compiler";
    size_t size = (size_t)(end - start), length;
    char *data = malloc(size + 1), *p, *next;
    bool in_window = true;
    FILE *file;

    *texts = *large = 0;
    if (!data || !(file = fopen(log_path, "rb")))
    {
        printf("vkmsltext: cannot read MESA_LOG_FILE %s\n", log_path);
        free(data);
        return false;
    }
    fseek(file, (long)start, SEEK_SET);
    size = fread(data, 1, size, file);
    fclose(file);
    data[size] = 0;
    for (p = strstr(data, marker); p; p = next)
    {
        next = strstr(p + 1, marker);
        length = next ? (size_t)(next - p) : (size_t)(data + size - p);
        (*texts)++;
        if (length < TEXT_LARGE) continue;
        (*large)++;
        if (length < TEXT_MIN || length > TEXT_MAX)
        {
            printf("vkmsltext: a large shader's MSL text is %zu bytes, not within [%u, %u]\n",
                   length, TEXT_MIN, TEXT_MAX);
            in_window = false;
        }
    }
    free(data);
    return in_window;
}

/* Creates a pipeline whose fragment shader no other pipeline has. */
static bool create_own(uint32_t steps, uint32_t multiplier, VkPipeline *pipeline)
{
    VkShaderModule module;
    uint32_t *code;
    size_t size = build_fragment(steps, multiplier, &code);
    bool created;

    if (!size)
    {
        printf("vkmsltext: out of memory for the SPIR-V\n");
        return false;
    }
    created = create_module(code, size, &module);
    free(code);
    if (!created) return false;
    created = create_pipeline(module, VK_NULL_HANDLE, NULL, pipeline);
    vkDestroyShaderModule(device, module, NULL);
    return created;
}

/* Records a draw of the whole target with pipeline. */
static void record_draw(VkPipeline pipeline)
{
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = target_view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };
    VkViewport viewport = { 0.0f, 0.0f, SIZE, SIZE, 0.0f, 1.0f };
    VkRect2D scissor = { { 0, 0 }, { SIZE, SIZE } };

    vkCmdBeginRendering(cmd, &rendering);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}

/* Waits until count pipelines are compiled. KosmicKrisp compiles them after
 * vkCreateGraphicsPipelines has returned, and the texts of the compiles that
 * run are on the heap uncompressed, which no pipeline keeps. Vulkan has no call
 * that waits for them, but KosmicKrisp needs the compiled pipeline to record
 * a draw. The draws are never submitted. */
static bool finish_compiles(const VkPipeline *pipelines, uint32_t count)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    uint32_t i;

    for (i = 0; i < count; i++)
    {
        if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
            !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
            return false;
        record_draw(pipelines[i]);
        if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return false;
    }
    return ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer");
}

/* Creates SETS pipelines with fragment shaders of steps steps and returns the
 * growth of the heap, once they are compiled, and of the log. */
static bool create_set(uint32_t steps, VkPipeline *pipelines, int64_t *heap, uint64_t *log)
{
    uint64_t log_start, log_end;
    uint64_t heap_start;
    uint32_t i;

    if (!log_size(&log_start)) return false;
    heap_start = heap_in_use();
    for (i = 0; i < SETS; i++)
        if (!create_own(steps, HASH_MULTIPLIER + 2 * (i + 1), &pipelines[i])) return false;
    if (!finish_compiles(pipelines, SETS)) return false;
    *heap = (int64_t)(heap_in_use() - heap_start);
    if (!log_size(&log_end)) return false;
    *log = log_end - log_start;
    return true;
}

/* Draws the large shader to the whole target with pipeline, under the
 * fragment shader invocations query when query is set, and returns 1 when
 * every pixel has the CPU's hash and the query counted every pixel, 0 when
 * not, -1 when it could not run. */
static int draw(VkPipeline pipeline, bool query, const char *what)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkImageMemoryBarrier2 to_attachment = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkImageMemoryBarrier2 to_transfer = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = target,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkBufferMemoryBarrier2 to_host = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
                                       .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
                                       .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                       .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                       .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                       .buffer = readback,
                                       .size = VK_WHOLE_SIZE };
    VkDependencyInfo before = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                .imageMemoryBarrierCount = 1,
                                .pImageMemoryBarriers = &to_attachment };
    VkDependencyInfo after_draw = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .imageMemoryBarrierCount = 1,
                                    .pImageMemoryBarriers = &to_transfer };
    VkDependencyInfo after_copy = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .bufferMemoryBarrierCount = 1,
                                    .pBufferMemoryBarriers = &to_host };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { SIZE, SIZE, 1 } };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    const uint64_t pixels = (uint64_t)SIZE * SIZE;
    uint32_t wrong = 0, x, y;
    uint64_t count = 0;

    memset(readback_data, 0, SIZE * SIZE * sizeof(uint32_t));
    vkResetQueryPool(device, queries, 0, 1);
    if (!ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return -1;
    vkCmdPipelineBarrier2(cmd, &before);
    if (query) vkCmdBeginQuery(cmd, queries, 0, 0);
    record_draw(pipeline);
    if (query) vkCmdEndQuery(cmd, queries, 0);
    vkCmdPipelineBarrier2(cmd, &after_draw);
    vkCmdCopyImageToBuffer(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
    vkCmdPipelineBarrier2(cmd, &after_copy);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        return -1;
    if (query &&
        !ok(vkGetQueryPoolResults(device, queries, 0, 1, sizeof(count), &count, sizeof(count),
                                  VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
            "vkGetQueryPoolResults"))
        return -1;
    for (y = 0; y < SIZE; y++)
        for (x = 0; x < SIZE; x++)
            if (readback_data[y * SIZE + x] != hash(x, y, LARGE_STEPS)) wrong++;
    if (query)
        printf("vkmsltext: %s, under a fragment shader invocations query: %u of %llu pixels "
               "wrong, %llu invocations counted: %s\n",
               what, wrong, (unsigned long long)pixels, (unsigned long long)count,
               wrong || count < pixels ? "FAIL" : "ok");
    else
        printf("vkmsltext: %s: %u of %llu pixels wrong: %s\n", what, wrong,
               (unsigned long long)pixels, wrong ? "FAIL" : "ok");
    return !wrong && (!query || count >= pixels);
}

/* Creates a large pipeline with a pipeline cache and again from a second
 * cache made from the first's data, which has to be a cache hit. Sets *size
 * to the size of the data, and *compiles when a pipeline created from the
 * second cache with VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT
 * returns VK_PIPELINE_COMPILE_REQUIRED. */
static bool create_from_cache_data(VkPipeline *pipeline, size_t *size_out, bool *compiles)
{
    VkPipelineCacheCreateInfo cache_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    VkPipelineCache first, second;
    VkPipeline original;
    VkResult result;
    size_t size = 0;
    void *data;

    if (!ok(vkCreatePipelineCache(device, &cache_info, NULL, &first), "vkCreatePipelineCache") ||
        !create_pipeline(large_module, first, NULL, &original) ||
        !ok(vkGetPipelineCacheData(device, first, &size, NULL), "vkGetPipelineCacheData"))
        return false;
    if (!(data = malloc(size)))
    {
        printf("vkmsltext: out of memory for %zu bytes of cache data\n", size);
        return false;
    }
    if (!ok(vkGetPipelineCacheData(device, first, &size, data), "vkGetPipelineCacheData"))
        return false;
    cache_info.initialDataSize = size;
    cache_info.pInitialData = data;
    if (!ok(vkCreatePipelineCache(device, &cache_info, NULL, &second), "vkCreatePipelineCache"))
        return false;
    free(data);
    *size_out = size;
    printf("vkmsltext: %zu bytes of pipeline cache data, the limit is %u: %s\n", size,
           MAX_CACHE_DATA, size > MAX_CACHE_DATA ? "FAIL" : "ok");
    result = new_pipeline(large_module, second,
                          VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, NULL,
                          pipeline);
    *compiles = result == VK_PIPELINE_COMPILE_REQUIRED;
    if (result != VK_SUCCESS && !*compiles)
        return ok(result, "vkCreateGraphicsPipelines without compiling");
    printf("vkmsltext: a pipeline from the cache data without compiling: %s\n",
           *compiles ? "VK_PIPELINE_COMPILE_REQUIRED: FAIL" : "ok");
    return !*compiles || create_pipeline(large_module, second, NULL, pipeline);
}

static uint64_t now_ns(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* The process's physical footprint, which counts the memory of the Metal
 * objects too, as Activity Monitor's Memory column does. */
static uint64_t footprint(void)
{
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_vm_info_data_t info;

    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
        return 0;
    return info.phys_footprint;
}

/* Creates count pipelines with flags into cache, the i-th with the fragment
 * shader of multiplier seed + i, and adds the time spent in
 * vkCreateGraphicsPipelines to *ns and the pipelines that were cache hits to
 * *hits. Returns 0, 1 when vkCreateGraphicsPipelines failed, or 2 when the
 * program could not run. */
static int create_count(uint32_t count, uint32_t seed, VkPipelineCreateFlags flags,
                        VkPipelineCache cache, VkPipeline *pipelines, uint64_t *ns,
                        uint32_t *hits)
{
    VkPipelineCreationFeedback feedback;
    VkShaderModule module;
    uint32_t *code, i;
    uint64_t start;
    size_t size;
    bool created;

    for (i = 0; i < count; i++)
    {
        if (!(size = build_fragment(COUNT_STEPS, seed + i, &code)))
        {
            printf("vkmsltext: out of memory for the SPIR-V\n");
            return 2;
        }
        created = create_module(code, size, &module);
        free(code);
        if (!created) return 2;
        memset(&feedback, 0, sizeof(feedback));
        start = now_ns();
        created = ok(new_pipeline(module, cache, flags, &feedback, &pipelines[i]),
                     "vkCreateGraphicsPipelines");
        *ns += now_ns() - start;
        vkDestroyShaderModule(device, module, NULL);
        if (!created)
        {
            printf("vkmsltext: count: pipeline %u of %u: FAIL\n", i + 1, count);
            return 1;
        }
        if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT)
            (*hits)++;
    }
    return 0;
}

static bool print_half(const char *what, uint32_t count, const VkPipeline *pipelines, uint64_t ns,
                       uint64_t heap_start, uint64_t footprint_start)
{
    uint64_t start = now_ns(), wait_ns;

    if (!finish_compiles(pipelines, count)) return false;
    wait_ns = now_ns() - start;
    printf("vkmsltext: count: %s: %.1f ms in vkCreateGraphicsPipelines, %.3f ms per pipeline, "
           "%.1f ms more until all were compiled, heap %+lld KiB, physical footprint %+lld KiB\n",
           what, ns / 1e6, ns / 1e6 / count, wait_ns / 1e6,
           ((long long)heap_in_use() - (long long)heap_start) / 1024,
           ((long long)footprint() - (long long)footprint_start) / 1024);
    return true;
}

/* The count mode: see the comment at the top. */
static int run_count(uint32_t count, bool stats)
{
    VkPipelineCacheCreateInfo cache_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
    uint32_t seed = (uint32_t)time(NULL) ^ ((uint32_t)getpid() << 16), hits = 0, i;
    uint64_t heap_start, footprint_start, ns = 0;
    VkPipelineCache first, second;
    VkPipeline *pipelines;
    size_t size = 0;
    void *data;
    int result;

    if (!create_device(stats) || !create_objects(stats)) return 2;
    if (!(pipelines = calloc(count, sizeof(*pipelines))))
    {
        printf("vkmsltext: out of memory for %u pipelines\n", count);
        return 2;
    }
    printf("vkmsltext: count: %u pipelines, fragment shaders of %u steps, "
           "pipelineStatisticsQuery %s, seed %#x\n",
           count, COUNT_STEPS, stats ? "on" : "off", seed);

    heap_start = heap_in_use();
    footprint_start = footprint();
    if (!ok(vkCreatePipelineCache(device, &cache_info, NULL, &first), "vkCreatePipelineCache"))
        return 2;
    if ((result = create_count(count, seed, 0, first, pipelines, &ns, &hits)))
        return result;
    if (!print_half("into an empty cache", count, pipelines, ns, heap_start, footprint_start))
        return 2;
    if (!ok(vkGetPipelineCacheData(device, first, &size, NULL), "vkGetPipelineCacheData"))
        return 2;
    if (!(data = malloc(size)))
    {
        printf("vkmsltext: out of memory for %zu bytes of cache data\n", size);
        return 2;
    }
    if (!ok(vkGetPipelineCacheData(device, first, &size, data), "vkGetPipelineCacheData"))
        return 2;
    printf("vkmsltext: count: %zu KiB of pipeline cache data, %zu bytes per pipeline\n",
           size / 1024, size / count);
    for (i = 0; i < count; i++)
        vkDestroyPipeline(device, pipelines[i], NULL);
    vkDestroyPipelineCache(device, first, NULL);

    heap_start = heap_in_use();
    footprint_start = footprint();
    ns = 0;
    hits = 0;
    cache_info.initialDataSize = size;
    cache_info.pInitialData = data;
    if (!ok(vkCreatePipelineCache(device, &cache_info, NULL, &second), "vkCreatePipelineCache"))
        return 2;
    if ((result = create_count(count, seed,
                               VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT, second,
                               pipelines, &ns, &hits)))
        return result;
    if (!print_half("from the cache data", count, pipelines, ns, heap_start, footprint_start))
        return 2;
    free(data);
    printf("vkmsltext: count: %u of %u pipelines from the cache data were cache hits: %s\n",
           hits, count, hits == count ? "ok" : "FAIL");
    return hits == count ? 0 : 1;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkmsltext",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    VkPipeline warm_small, warm_large, small[SETS], large[SETS], cached;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int64_t small_heap, large_heap;
    uint64_t small_log, large_log, large_start;
    uint32_t texts, large_texts, count = 0;
    size_t cache_data = 0;
    double ratio;
    bool kept, compiles = false, wrong = false;
    int result, i;
    char *end = NULL;
    void *loader;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc >= 4 && argc <= 5 && !strcmp(argv[2], "count") &&
        (argc == 4 || !strcmp(argv[4], "stats")))
        count = (uint32_t)strtoul(argv[3], &end, 10);
    if (argc != 2 && (!end || *end || !count || count > COUNT_MAX))
    {
        printf("usage: %s <libvulkan.1.dylib> [count <1 to %u> [stats]]\n", argv[0], COUNT_MAX);
        return 2;
    }
    if (!count && (!(log_path = getenv("MESA_LOG_FILE")) || !getenv("MESA_KK_DEBUG")))
    {
        printf("vkmsltext: run it with MESA_KK_DEBUG=msl and MESA_LOG_FILE set\n");
        return 2;
    }
    start_watchdog(count ? WATCHDOG_SECONDS + count / COUNT_PIPELINES_PER_SECOND
                         : WATCHDOG_SECONDS);
    /* A disk hit logs no MSL text, and would stand in for the cache data of
     * the pipelines created from it. */
    if (setenv("MESA_SHADER_CACHE_DISABLE", "true", 1))
    {
        printf("vkmsltext: cannot set MESA_SHADER_CACHE_DISABLE\n");
        return 2;
    }
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkmsltext: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkmsltext: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkmsltext: the loader has no %s\n", #name);                                        \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (count)
    {
        result = run_count(count, argc == 5);
        if (result == 2) printf("vkmsltext: COULD NOT RUN\n");
        return result;
    }
    /* One pipeline of each kind first, so that what the first pipelines of a
     * device allocate once is not counted. */
    if (!create_device(true) || !create_objects(true) ||
        !create_pipeline(small_module, VK_NULL_HANDLE, NULL, &warm_small) ||
        !create_pipeline(large_module, VK_NULL_HANDLE, NULL, &warm_large) ||
        !finish_compiles(&warm_small, 1) || !finish_compiles(&warm_large, 1) ||
        !create_set(SMALL_STEPS, small, &small_heap, &small_log) ||
        !log_size(&large_start) || !create_set(LARGE_STEPS, large, &large_heap, &large_log))
    {
        printf("vkmsltext: COULD NOT RUN\n");
        return 2;
    }
    if (!check_texts(large_start, large_start + large_log, &texts, &large_texts))
    {
        printf("vkmsltext: COULD NOT RUN, LARGE_STEPS has to change with KosmicKrisp's MSL\n");
        return 2;
    }
    if (large_texts < SETS || large_log <= small_log)
    {
        printf("vkmsltext: COULD NOT RUN, the large set logged %u MSL texts, %u of them large, "
               "not %u: the fragment shader of each pipeline\n",
               texts, large_texts, SETS);
        return 2;
    }
    if (large_texts > SETS)
    {
        printf("vkmsltext: creating %u large pipelines wrote %u large MSL texts, not one each: "
               "FAIL\n",
               SETS, large_texts);
        return 1;
    }
    ratio = (double)(large_heap - small_heap) / (double)(large_log - small_log);
    kept = ratio >= MAX_RATIO;
    printf("vkmsltext: %u pipelines each: the small set grew the heap by %lld KiB and logged "
           "%llu KiB of MSL, the large set %lld KiB and %llu KiB\n",
           SETS, (long long)small_heap / 1024, (unsigned long long)small_log / 1024,
           (long long)large_heap / 1024, (unsigned long long)large_log / 1024);
    printf("vkmsltext: the large pipelines keep %.2f times their extra MSL text, the limit is "
           "%.2f: %s\n",
           ratio, MAX_RATIO, kept ? "FAIL" : "ok");

    for (i = 0; i < 4; i++)
    {
        if (i == 2 && !create_from_cache_data(&cached, &cache_data, &compiles))
        {
            printf("vkmsltext: COULD NOT RUN\n");
            return 2;
        }
        result = draw(i < 2 ? warm_large : cached, i & 1,
                      i < 2 ? "a large pipeline" : "a large pipeline from cache data");
        if (result < 0)
        {
            printf("vkmsltext: COULD NOT RUN\n");
            return 2;
        }
        wrong |= !result;
    }
    kept |= cache_data > MAX_CACHE_DATA || compiles;
    printf("vkmsltext: %s\n", wrong ? "a draw or a query was wrong: FAIL"
                              : kept ? "the pipelines or their cache data keep too much: FAIL"
                                     : "PASS");
    return wrong ? 3 : kept ? 1 : 0;
}
