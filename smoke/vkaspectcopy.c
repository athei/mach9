/*
 * vkaspectcopy <libvulkan.1.dylib>: check that vkCmdCopyImage of only the
 * depth or only the stencil of D32_SFLOAT_S8_UINT images leaves the other
 * aspect of the destination alone. Metal keeps both in one texture and its
 * texture-to-texture copy always copies both, so KosmicKrisp has to copy a
 * single aspect another way. D3D12's CopyTextureRegion of one plane is such
 * a copy.
 *
 * Every case fills two images of 16x16 texels and two layers with depth and
 * stencil values that differ from texel to texel, one aspect at a time from a
 * buffer, records its regions in one vkCmdCopyImage, reads both aspects of
 * both images back and compares every texel with what the regions should have
 * left. The cases:
 *
 *   depth       the depth of some texels to other texels of another layer
 *   stencil     the same for the stencil
 *   same-image  the depth and the stencil within one image, from different
 *               texels and layers to the same texels
 *   mixed       a stencil region of an odd number of bytes ahead of a depth
 *               region, and a region of both aspects
 *   layers      both layers at once, the depth of the whole image and the
 *               stencil of a part of it
 *   both        both aspects in one region
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case left a wrong texel, 0 otherwise. Build it against the Vulkan
 * headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define SIZE 16
#define LAYERS 2
#define IMAGES 2
#define MAX_REGIONS 3
#define FORMAT VK_FORMAT_D32_SFLOAT_S8_UINT
#define WAIT_NS 3000000000ull
/* Above the wait, so work that does not end is reported as such. */
#define WATCHDOG_SECONDS 5

#define D VK_IMAGE_ASPECT_DEPTH_BIT
#define S VK_IMAGE_ASPECT_STENCIL_BIT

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
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImage)                                                                              \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The texels of an image, as the buffer copies read and write them. */
struct texels
{
    float depth[LAYERS][SIZE][SIZE];
    uint8_t stencil[LAYERS][SIZE][SIZE];
};

struct region
{
    VkImageAspectFlags aspects;
    uint32_t src_layer, src_x, src_y;
    uint32_t dst_layer, dst_x, dst_y;
    uint32_t width, height, layers;
};

/* The regions go from the first image to the second, or within the first. */
struct copy_case
{
    const char *name;
    bool same_image;
    uint32_t region_count;
    struct region regions[MAX_REGIONS];
};

static const struct copy_case cases[] = {
    { "depth", false, 2, { { D, 0, 2, 3, 1, 9, 8, 1, 1, 1 }, { D, 1, 5, 1, 0, 4, 10, 4, 3, 1 } } },
    { "stencil",
      false,
      2,
      { { S, 0, 2, 3, 1, 9, 8, 1, 1, 1 }, { S, 1, 5, 1, 0, 4, 10, 4, 3, 1 } } },
    { "same-image",
      true,
      2,
      { { D, 0, 1, 1, 1, 8, 8, 2, 2, 1 }, { S, 1, 3, 4, 1, 8, 8, 2, 2, 1 } } },
    { "mixed",
      false,
      3,
      { { S, 0, 0, 0, 0, 7, 7, 3, 3, 1 },
        { D, 1, 4, 4, 0, 7, 7, 3, 3, 1 },
        { D | S, 1, 0, 9, 1, 1, 1, 5, 2, 1 } } },
    { "layers",
      false,
      2,
      { { D, 0, 0, 0, 0, 0, 0, SIZE, SIZE, LAYERS }, { S, 0, 1, 2, 0, 5, 6, 7, 9, LAYERS } } },
    { "both", false, 1, { { D | S, 0, 1, 2, 1, 6, 5, 4, 4, 1 } } },
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static uint32_t queue_family;
static VkDevice device;
static VkQueue queue;
static VkCommandPool command_pool;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkaspectcopy: %s failed: %d\n", what, (int)result);
    return false;
}

static void on_alarm(int sig)
{
    static const char text[] = "vkaspectcopy: no result within the watchdog's limit\n";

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
        printf("vkaspectcopy: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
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
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkaspectcopy: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkaspectcopy: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_GRAPHICS_BIT) break;
    if (queue_family == count)
    {
        printf("vkaspectcopy: no queue family with graphics\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    pool.queueFamilyIndex = queue_family;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return ok(vkCreateCommandPool(device, &pool, NULL, &command_pool), "vkCreateCommandPool");
}

static bool create_buffer(VkBuffer *buffer, struct texels **map)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = IMAGES * sizeof(struct texels),
                                .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(req,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)map), "vkMapMemory");
}

static bool create_image(VkImage *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = FORMAT,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = LAYERS,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                        VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    return allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) &&
           ok(vkBindImageMemory(device, *image, memory, 0), "vkBindImageMemory");
}

/* Every texel of both images gets a depth of its own, and a stencil that
 * differs from those of the texels the regions copy to it. */
static void fill(struct texels texels[IMAGES])
{
    uint32_t i, l, x, y;

    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < LAYERS; l++)
            for (y = 0; y < SIZE; y++)
                for (x = 0; x < SIZE; x++)
                {
                    uint32_t n = y * SIZE + x;
                    texels[i].depth[l][y][x] = (float)((i * LAYERS + l) * SIZE * SIZE + n) / 2048;
                    texels[i].stencil[l][y][x] = (uint8_t)(n + i * 128 + l * 72);
                }
}

/* What <c> leaves in <expected>, which holds the values of <initial>. */
static void apply(const struct copy_case *c, const struct texels *initial, struct texels *expected)
{
    const struct texels *src = &initial[0];
    struct texels *dst = &expected[c->same_image ? 0 : 1];
    uint32_t i, l, x, y;

    for (i = 0; i < c->region_count; i++)
    {
        const struct region *r = &c->regions[i];
        for (l = 0; l < r->layers; l++)
            for (y = 0; y < r->height; y++)
                for (x = 0; x < r->width; x++)
                {
                    uint32_t sl = r->src_layer + l, sy = r->src_y + y, sx = r->src_x + x;
                    uint32_t dl = r->dst_layer + l, dy = r->dst_y + y, dx = r->dst_x + x;
                    if (r->aspects & D) dst->depth[dl][dy][dx] = src->depth[sl][sy][sx];
                    if (r->aspects & S) dst->stencil[dl][dy][dx] = src->stencil[sl][sy][sx];
                }
    }
}

static void barrier(VkCommandBuffer cmd)
{
    VkMemoryBarrier memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT |
                                                VK_ACCESS_TRANSFER_WRITE_BIT };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1,
                         &memory, 0, NULL, 0, NULL);
}

/* The two copies between <buffer> and all of image <i>, one per aspect. */
static void buffer_regions(uint32_t i, VkBufferImageCopy regions[2])
{
    VkDeviceSize base = i * sizeof(struct texels);
    VkBufferImageCopy region = { .imageExtent = { SIZE, SIZE, 1 } };

    regions[0] = regions[1] = region;
    regions[0].bufferOffset = base + offsetof(struct texels, depth);
    regions[0].imageSubresource = (VkImageSubresourceLayers){ D, 0, 0, LAYERS };
    regions[1].bufferOffset = base + offsetof(struct texels, stencil);
    regions[1].imageSubresource = (VkImageSubresourceLayers){ S, 0, 0, LAYERS };
}

static bool run_copies(const struct copy_case *c, const VkImage images[IMAGES], VkBuffer upload,
                       VkBuffer readback)
{
    VkCommandBufferAllocateInfo allocate_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                             .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                             .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkImageMemoryBarrier to_general[IMAGES];
    VkBufferImageCopy buffer_copies[2];
    VkImageCopy copies[MAX_REGIONS];
    VkCommandBuffer cmd;
    VkFence fence;
    uint32_t i;

    if (!ok(vkAllocateCommandBuffers(device, &allocate_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    for (i = 0; i < IMAGES; i++)
        to_general[i] =
            (VkImageMemoryBarrier){ .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                    .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                    .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                    .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                    .image = images[i],
                                    .subresourceRange = { D | S, 0, 1, 0, LAYERS } };
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, NULL, 0, NULL, IMAGES, to_general);
    for (i = 0; i < IMAGES; i++)
    {
        buffer_regions(i, buffer_copies);
        vkCmdCopyBufferToImage(cmd, upload, images[i], VK_IMAGE_LAYOUT_GENERAL, 2, buffer_copies);
    }
    barrier(cmd);
    for (i = 0; i < c->region_count; i++)
    {
        const struct region *r = &c->regions[i];
        copies[i] =
            (VkImageCopy){ .srcSubresource = { r->aspects, 0, r->src_layer, r->layers },
                           .srcOffset = { (int32_t)r->src_x, (int32_t)r->src_y, 0 },
                           .dstSubresource = { r->aspects, 0, r->dst_layer, r->layers },
                           .dstOffset = { (int32_t)r->dst_x, (int32_t)r->dst_y, 0 },
                           .extent = { r->width, r->height, 1 } };
    }
    vkCmdCopyImage(cmd, images[0], VK_IMAGE_LAYOUT_GENERAL, images[c->same_image ? 0 : 1],
                   VK_IMAGE_LAYOUT_GENERAL, c->region_count, copies);
    barrier(cmd);
    for (i = 0; i < IMAGES; i++)
    {
        buffer_regions(i, buffer_copies);
        vkCmdCopyImageToBuffer(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, readback, 2, buffer_copies);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                         &host, 0, NULL, 0, NULL);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence"))
        return false;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    return ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences");
}

/* Prints the result line of <c>; returns whether every texel is as expected. */
static bool compare(const struct copy_case *c, const struct texels *expected,
                    const struct texels *got)
{
    uint32_t depth_wrong = 0, stencil_wrong = 0, i, l, x, y;
    char first[160] = "";

    for (i = 0; i < IMAGES; i++)
        for (l = 0; l < LAYERS; l++)
            for (y = 0; y < SIZE; y++)
                for (x = 0; x < SIZE; x++)
                {
                    float want_d = expected[i].depth[l][y][x], got_d = got[i].depth[l][y][x];
                    uint8_t want_s = expected[i].stencil[l][y][x], got_s = got[i].stencil[l][y][x];
                    bool bad_d = want_d != got_d, bad_s = want_s != got_s;

                    if ((bad_d || bad_s) && !first[0])
                        snprintf(first, sizeof(first),
                                 "; first at image %u layer %u texel %u,%u: depth %f for %f, "
                                 "stencil %u for %u",
                                 i, l, x, y, got_d, want_d, got_s, want_s);
                    depth_wrong += bad_d;
                    stencil_wrong += bad_s;
                }
    if (!depth_wrong && !stencil_wrong)
    {
        printf("vkaspectcopy: %s: ok\n", c->name);
        return true;
    }
    printf("vkaspectcopy: %s: %u depth and %u stencil texels wrong%s\n", c->name, depth_wrong,
           stencil_wrong, first);
    return false;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkaspectcopy",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    static struct texels initial[IMAGES], expected[IMAGES];
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    struct texels *upload_map, *readback_map;
    VkBuffer upload, readback;
    VkImage images[IMAGES];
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
        printf("vkaspectcopy: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkaspectcopy: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkaspectcopy: the loader has no %s\n", #name);                                     \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_buffer(&upload, &upload_map) ||
        !create_buffer(&readback, &readback_map) || !create_image(&images[0]) ||
        !create_image(&images[1]))
        return 2;

    fill(initial);
    memcpy(upload_map, initial, sizeof(initial));
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        memcpy(expected, initial, sizeof(expected));
        apply(&cases[i], initial, expected);
        memset(readback_map, 0xff, sizeof(initial));
        if (!run_copies(&cases[i], images, upload, readback)) return 2;
        if (!compare(&cases[i], expected, readback_map)) failed++;
    }
    if (failed)
        printf("vkaspectcopy: FAIL, %d cases failed\n", failed);
    else
        printf("vkaspectcopy: PASS\n");
    /* The process exits without destroying anything. */
    return failed ? 1 : 0;
}
