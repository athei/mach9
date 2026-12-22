/*
 * vkpassorder <libvulkan.1.dylib>: check that render passes in a row on the
 * same color targets keep each other's colors without a barrier, for a program
 * with the engine name of vkd3d-proton. D3D12 orders such passes, Vulkan does
 * not, and vkd3d-proton has a barrier between them only when the image layout
 * changes, so KosmicKrisp orders the passes of this engine itself.
 *
 * Every case records a pass per texel. Each pass loads all of the targets,
 * clears its own texel and stores them, so a pass that overlaps with another
 * one loses that one's texel. The cases:
 *
 *   one-list    all passes in one command buffer
 *   lists       a command buffer a pass, all in one submission
 *   submits     a command buffer and a submission a pass
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case lost a color, 0 otherwise. Build it against the Vulkan headers
 * (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#define SIZE 32
#define TEXELS (SIZE * SIZE)
#define TARGETS 8
#define FORMAT VK_FORMAT_R32_SFLOAT
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define ALL VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
#define ANY (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)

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
    X(vkCreateCommandPool)                                                                         \
    X(vkResetCommandPool)                                                                          \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier2)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum split
{
    ONE_LIST,
    LISTS,
    SUBMITS,
};

static const struct
{
    const char *name;
    enum split split;
} cases[] = { { "one-list", ONE_LIST }, { "lists", LISTS }, { "submits", SUBMITS } };

/* A command buffer a pass, one ahead of the passes and one behind them. */
#define MAX_COMMANDS (TEXELS + 2)

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;
static VkCommandBuffer commands[MAX_COMMANDS];
static VkFence fence;
static VkImage images[TARGETS];
static VkImageView views[TARGETS];
/* The targets, read back one behind the other. */
static VkBuffer texel_buffer;
static float *texel_map;

/* The command buffers the case has begun so far. */
static uint32_t command_count;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkpassorder: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkpassorder: no result within the watchdog's limit\n";

    (void)sig;
    write(STDOUT_FILENO, text, sizeof(text) - 1);
    _exit(2);
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == memory_properties.memoryTypeCount)
    {
        printf("vkpassorder: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

static bool create_device(void)
{
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan13Features features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkpassorder: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkpassorder: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkpassorder: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_commands(void)
{
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                         .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                         .commandBufferCount = MAX_COMMANDS };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

    if (!ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool"))
        return false;
    info.commandPool = command_pool;
    return ok(vkAllocateCommandBuffers(device, &info, commands), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence");
}

static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = TARGETS * TEXELS * sizeof(float),
                                .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &texel_buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, texel_buffer, &req);
    return allocate(req,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, texel_buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&texel_map), "vkMapMemory");
}

static bool create_target(uint32_t target)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = FORMAT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, &images[target]), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, images[target], &req);
    if (!allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) ||
        !ok(vkBindImageMemory(device, images[target], memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = images[target];
    return ok(vkCreateImageView(device, &view_info, NULL, &views[target]), "vkCreateImageView");
}

static void full_barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = ALL | VK_PIPELINE_STAGE_2_HOST_BIT,
                                .srcAccessMask = ANY,
                                .dstStageMask = ALL | VK_PIPELINE_STAGE_2_HOST_BIT,
                                .dstAccessMask = ANY };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &memory };

    vkCmdPipelineBarrier2(cmd, &info);
}

static float color_of(uint32_t target, uint32_t texel)
{
    return (float)(1 + target * TEXELS + texel);
}

/* A pass that clears <texel> in every target and keeps the others. */
static void pass(VkCommandBuffer cmd, uint32_t texel)
{
    VkRenderingAttachmentInfo attachments[TARGETS];
    VkClearAttachment clears[TARGETS];
    VkClearRect rect = { { { (int32_t)(texel % SIZE), (int32_t)(texel / SIZE) }, { 1, 1 } }, 0, 1 };
    VkRenderingInfo info = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                             .renderArea = { .extent = { SIZE, SIZE } },
                             .layerCount = 1,
                             .colorAttachmentCount = TARGETS,
                             .pColorAttachments = attachments };
    uint32_t i;

    for (i = 0; i < TARGETS; i++)
    {
        attachments[i] =
            (VkRenderingAttachmentInfo){ .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                         .imageView = views[i],
                                         .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                         .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
        clears[i] = (VkClearAttachment){ .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                         .colorAttachment = i };
        clears[i].clearValue.color.float32[0] = color_of(i, texel);
    }
    vkCmdBeginRendering(cmd, &info);
    vkCmdClearAttachments(cmd, TARGETS, clears, 1, &rect);
    vkCmdEndRendering(cmd);
}

static VkCommandBuffer begin(void)
{
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkCommandBuffer cmd = commands[command_count++];

    return ok(vkBeginCommandBuffer(cmd, &info), "vkBeginCommandBuffer") ? cmd : VK_NULL_HANDLE;
}

static bool end(VkCommandBuffer cmd)
{
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
}

/* Clears the targets to 0 ahead of the passes. */
static bool record_clear(void)
{
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkImageMemoryBarrier2 to_general[TARGETS];
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .imageMemoryBarrierCount = TARGETS,
                              .pImageMemoryBarriers = to_general };
    VkClearColorValue zero = { 0 };
    VkCommandBuffer cmd = begin();
    uint32_t i;

    if (!cmd) return false;
    for (i = 0; i < TARGETS; i++)
        to_general[i] =
            (VkImageMemoryBarrier2){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                     .srcStageMask = ALL,
                                     .srcAccessMask = ANY,
                                     .dstStageMask = ALL,
                                     .dstAccessMask = ANY,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = images[i],
                                     .subresourceRange = range };
    vkCmdPipelineBarrier2(cmd, &info);
    for (i = 0; i < TARGETS; i++)
        vkCmdClearColorImage(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
    full_barrier(cmd);
    return end(cmd);
}

/* Records the passes, with no barrier between them. */
static bool record_passes(enum split split)
{
    VkCommandBuffer cmd = begin();
    uint32_t i;

    if (!cmd) return false;
    for (i = 0; i < TEXELS; i++)
    {
        if (i && split != ONE_LIST && (!end(cmd) || !(cmd = begin()))) return false;
        pass(cmd, i);
    }
    return end(cmd);
}

/* Copies the targets to the buffer. */
static bool record_readback(void)
{
    VkCommandBuffer cmd = begin();
    uint32_t i;

    if (!cmd) return false;
    full_barrier(cmd);
    for (i = 0; i < TARGETS; i++)
    {
        VkBufferImageCopy copy = { .bufferOffset = i * TEXELS * sizeof(float),
                                   .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                   .imageExtent = { SIZE, SIZE, 1 } };

        vkCmdCopyImageToBuffer(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, texel_buffer, 1, &copy);
    }
    full_barrier(cmd);
    return end(cmd);
}

static bool run_passes(enum split split)
{
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO };
    uint32_t i;

    command_count = 0;
    if (!ok(vkResetCommandPool(device, command_pool, 0), "vkResetCommandPool") || !record_clear() ||
        !record_passes(split) || !record_readback())
        return false;
    submit.commandBufferCount = split == SUBMITS ? 1 : command_count;
    for (i = 0; i < command_count; i += submit.commandBufferCount)
    {
        bool last = i + submit.commandBufferCount == command_count;

        submit.pCommandBuffers = &commands[i];
        if (!ok(vkQueueSubmit(queue, 1, &submit, last ? fence : VK_NULL_HANDLE), "vkQueueSubmit"))
            return false;
    }
    return ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

/* The texels that do not have the color of their pass. */
static uint32_t count_lost(void)
{
    uint32_t lost = 0, i, j;

    for (i = 0; i < TARGETS; i++)
        for (j = 0; j < TEXELS; j++)
            lost += texel_map[i * TEXELS + j] != color_of(i, j);
    return lost;
}

int main(int argc, char **argv)
{
    /* The engine name is what KosmicKrisp goes by. */
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkpassorder",
                              .pEngineName = "vkd3d",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    void *loader;
    int failed = 0;
    size_t i;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    signal(SIGALRM, on_alarm);
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkpassorder: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkpassorder: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkpassorder: the loader has no %s\n", #name);                                      \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_commands() || !create_buffer()) return 2;
    for (i = 0; i < TARGETS; i++)
        if (!create_target((uint32_t)i)) return 2;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        uint32_t lost, j;

        for (j = 0; j < TARGETS * TEXELS; j++)
            texel_map[j] = -1;
        if (!run_passes(cases[i].split)) return 2;
        lost = count_lost();
        if (!lost)
        {
            printf("vkpassorder: %s: ok\n", cases[i].name);
            continue;
        }
        printf("vkpassorder: %s: %u of %u texels lost\n", cases[i].name, lost, TARGETS * TEXELS);
        failed++;
    }
    if (failed)
        printf("vkpassorder: FAIL, %d cases failed\n", failed);
    else
        printf("vkpassorder: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
