/*
 * vkmemtypes <libvulkan.1.dylib>: check the memory types and the vendor ID
 * KosmicKrisp reports for an application by its engine and application name,
 * as bundle-wine.sh checks.
 *
 * KosmicKrisp reports one memory type, DEVICE_LOCAL | HOST_VISIBLE |
 * HOST_COHERENT | HOST_CACHED (0xf), on one heap. Its driconf option
 * kk_expose_device_local_only_memory_type, which 00-kk-defaults.conf turns on
 * for the engine "idTech", adds a type with DEVICE_LOCAL alone (0x1) on the
 * same heap, at index 0 since the spec orders a type whose flags are a strict
 * subset of another's first. DOOM Eternal expects such a type; vkd3d-proton
 * reports a device as UMA only when every type is HOST_VISIBLE, so it has to
 * keep the one type.
 *
 * The vendor ID is Apple's, 0x106b. Wolfenstein: Youngblood gets Intel's,
 * 0x8086, from force_vk_vendor in the same file: it takes host-visible memory
 * in blocks of 32 MiB, or of 40 MiB on Intel, and needs 36 MiB for one buffer.
 *
 * One instance per engine name: none, "idTech" and "vkd3d", and one with the
 * engine and application name of Wolfenstein: Youngblood. Each prints the
 * vendor ID, device type, heaps and types, and is checked for:
 *
 *   none, vkd3d   one type, 0xf on heap 0, vendor ID 0x106b
 *   idTech        two types, 0x1 then 0xf, both on heap 0, vendor ID 0x106b
 *   Youngblood    the types of idTech, vendor ID 0x8086
 *
 * and in each, a buffer and an optimal image that may take every type, an
 * image with HOST_TRANSFER usage that may not take the DEVICE_LOCAL-only type
 * (KosmicKrisp leaves types without HOST_VISIBLE out for it), and
 * identicalMemoryTypeRequirements true only while there is no such type. For
 * idTech it then allocates a buffer and an image from the DEVICE_LOCAL-only
 * type, copies a pattern from a host-visible buffer into the buffer, from
 * there into the image and from the image into a second host-visible buffer,
 * and compares every word.
 *
 * Prints a line per step and exits with 1 when a check fails or a word reads
 * back wrong, 2 when a step could not run, a failed submit or wait included,
 * 0 otherwise. Build it against the Vulkan headers (-I) the loader was built
 * with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 64
#define HEIGHT 64
#define WORDS (WIDTH * HEIGHT)
#define SIZE (WORDS * 4)

#define VENDOR_APPLE 0x106b
#define VENDOR_INTEL 0x8086

#define ALL_FLAGS                                                                                  \
    (VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |                   \
     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)

#define FUNCS(X)                                                                                   \
    X(vkDestroyInstance)                                                                           \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties2)                                                              \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkDestroyDevice)                                                                             \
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
    X(vkCmdCopyBuffer)                                                                             \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkQueueSubmit)                                                                               \
    X(vkQueueWaitIdle)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkCreateInstance create_instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static uint32_t queue_family;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkmemtypes: %s failed: %d\n", what, (int)result);
    return false;
}

static VkResult create_buffer(VkBufferUsageFlags usage, VkBuffer *buffer)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = SIZE,
                                .usage = usage,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };

    return vkCreateBuffer(device, &info, NULL, buffer);
}

static VkResult create_image(VkImageUsageFlags usage, VkImage *image)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = VK_FORMAT_R8G8B8A8_UNORM,
                               .extent = { WIDTH, HEIGHT, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = usage,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };

    return vkCreateImage(device, &info, NULL, image);
}

static bool allocate(VkMemoryRequirements req, uint32_t type, VkDeviceMemory *out)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size,
                                  .memoryTypeIndex = type };

    if (!(req.memoryTypeBits & (1u << type)))
    {
        printf("vkmemtypes: memory type %u is not in %#x\n", type, req.memoryTypeBits);
        return false;
    }
    return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
}

/* A host-visible buffer of SIZE bytes, mapped at *map. */
static bool host_buffer(VkBufferUsageFlags usage, uint32_t type, VkBuffer *buffer, void **map)
{
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(create_buffer(usage, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(req, type, &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, map), "vkMapMemory");
}

static void barrier(VkCommandBuffer cmd, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access,
                    VkImage image, VkImageLayout old_layout, VkImageLayout new_layout)
{
    VkMemoryBarrier memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = dst_access };
    VkImageMemoryBarrier image_barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, dst_stage, 0, 1, &memory, 0, NULL,
                         image ? 1 : 0, &image_barrier);
}

/* Copies a pattern from a host-visible buffer through a buffer and an image
 * in memory of <type> to a second host-visible buffer of <host_type>.
 * Returns 0, 1 or 2 like main. */
static int copy_through(uint32_t type, uint32_t host_type)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1
    };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { WIDTH, HEIGHT, 1 } };
    VkBufferCopy whole = { 0, 0, SIZE };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1 };
    VkBuffer upload, readback, device_buffer;
    VkDeviceMemory buffer_memory, image_memory;
    VkMemoryRequirements req;
    VkCommandBuffer cmd;
    uint32_t *in, *out;
    VkImage image;
    VkQueue queue;
    int i, wrong = 0;

    if (!host_buffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host_type, &upload, (void **)&in) ||
        !host_buffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT, host_type, &readback, (void **)&out))
        return 2;
    if (!ok(create_buffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          &device_buffer),
            "vkCreateBuffer"))
        return 2;
    vkGetBufferMemoryRequirements(device, device_buffer, &req);
    if (!allocate(req, type, &buffer_memory) ||
        !ok(vkBindBufferMemory(device, device_buffer, buffer_memory, 0), "vkBindBufferMemory"))
        return 2;
    if (!ok(create_image(VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &image),
            "vkCreateImage"))
        return 2;
    vkGetImageMemoryRequirements(device, image, &req);
    if (!allocate(req, type, &image_memory) ||
        !ok(vkBindImageMemory(device, image, image_memory, 0), "vkBindImageMemory"))
        return 2;
    printf("vkmemtypes: bound a buffer and an image to memory of type %u\n", type);

    for (i = 0; i < WORDS; i++)
    {
        in[i] = 0x9e3779b9u * (uint32_t)(i + 1);
        out[i] = 0;
    }

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return 2;
    vkCmdCopyBuffer(cmd, upload, device_buffer, 1, &whole);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, image,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd, device_buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &region);
    barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT, image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &region);
    barrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT, VK_NULL_HANDLE, 0, 0);
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) return 2;

    vkGetDeviceQueue(device, queue_family, 0, &queue);
    submit.pCommandBuffers = &cmd;
    if (!ok(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE), "vkQueueSubmit") ||
        !ok(vkQueueWaitIdle(queue), "vkQueueWaitIdle"))
        return 2;

    for (i = 0; i < WORDS; i++)
    {
        if (out[i] == in[i]) continue;
        if (wrong++ < 4) printf("vkmemtypes: word %d read back %#x, wrote %#x\n", i, out[i], in[i]);
    }
    if (wrong)
    {
        printf("vkmemtypes: %d of %d words read back wrong through memory of type %u\n", wrong,
               WORDS, type);
        return 1;
    }
    printf("vkmemtypes: %d words read back through a buffer and an image in memory of type %u\n",
           WORDS, type);
    return 0;
}

static bool create_device(void)
{
    float priority = 1.0f;
    VkPhysicalDeviceHostImageCopyFeatures host_copy = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &host_copy };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &host_copy,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkQueueFamilyProperties families[16];
    uint32_t count = 16;

    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!host_copy.hostImageCopy)
    {
        printf("vkmemtypes: the device has no hostImageCopy\n");
        return false;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (queue_family = 0; queue_family < count; queue_family++)
        if (families[queue_family].queueFlags & VK_QUEUE_TRANSFER_BIT) break;
    if (queue_family == count)
    {
        printf("vkmemtypes: no queue family with transfer\n");
        return false;
    }
    queue_info.queueFamilyIndex = queue_family;
    return ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice");
}

/* The memoryTypeBits of a new buffer and images, in *buffer_bits,
 * *image_bits and *host_transfer_bits. */
static bool type_bits(uint32_t *buffer_bits, uint32_t *image_bits, uint32_t *host_transfer_bits)
{
    VkMemoryRequirements req;
    VkBuffer buffer;
    VkImage image;

    if (!ok(create_buffer(VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          &buffer),
            "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    *buffer_bits = req.memoryTypeBits;
    if (!ok(create_image(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &image),
            "vkCreateImage"))
        return false;
    vkGetImageMemoryRequirements(device, image, &req);
    *image_bits = req.memoryTypeBits;
    if (!ok(create_image(VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_HOST_TRANSFER_BIT, &image),
            "vkCreateImage with HOST_TRANSFER usage"))
        return false;
    vkGetImageMemoryRequirements(device, image, &req);
    *host_transfer_bits = req.memoryTypeBits;
    return true;
}

/* Creates an instance with <application>, or this program's name when it is
 * NULL, and <engine> as its names and checks what its device reports. Returns
 * 0, 1 or 2 like main. */
static int check_engine(const char *application, const char *engine, bool device_local_only,
                        uint32_t vendor)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = application ? application : "mach9 vkmemtypes",
                              .pEngineName = engine,
                              .apiVersion = VK_API_VERSION_1_4 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    VkPhysicalDeviceHostImageCopyProperties host_copy = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_PROPERTIES
    };
    VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                          .pNext = &host_copy };
    uint32_t count = 1, i, all, buffer_bits, image_bits, host_transfer_bits;
    uint32_t host_type = device_local_only ? 1 : 0, want_count = device_local_only ? 2 : 1;
    VkInstance instance;
    char name[128];
    int status = 0;
    VkResult res;

    if (application)
        snprintf(name, sizeof(name), "application %s", application);
    else
        snprintf(name, sizeof(name), "engine %s", engine ? engine : "none");
    if (!ok(create_instance(&info, NULL, &instance), "vkCreateInstance")) return 2;
#define LOAD(fn)                                                                                   \
    if (!(fn = (PFN_##fn)get_instance_proc(instance, #fn)))                                        \
    {                                                                                              \
        printf("vkmemtypes: the loader has no %s\n", #fn);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkmemtypes: no Vulkan device, result %d\n", (int)res);
        return 2;
    }
    vkGetPhysicalDeviceProperties2(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    printf("vkmemtypes: %s: device %s, driverVersion %#x, vendorID %#x, deviceType %d\n",
           name, props.properties.deviceName, props.properties.driverVersion,
           props.properties.vendorID, (int)props.properties.deviceType);
    for (i = 0; i < memory_properties.memoryHeapCount; i++)
        printf("vkmemtypes: %s: heap %u: size %llu, flags %#x\n", name, i,
               (unsigned long long)memory_properties.memoryHeaps[i].size,
               memory_properties.memoryHeaps[i].flags);
    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        printf("vkmemtypes: %s: type %u: flags %#x, heap %u\n", name, i,
               memory_properties.memoryTypes[i].propertyFlags,
               memory_properties.memoryTypes[i].heapIndex);
    printf("vkmemtypes: %s: identicalMemoryTypeRequirements %u\n", name,
           host_copy.identicalMemoryTypeRequirements);

    if (props.properties.vendorID != vendor)
    {
        printf("vkmemtypes: %s: vendorID %#x, expected %#x\n", name,
               props.properties.vendorID, vendor);
        status = 1;
    }
    if (memory_properties.memoryTypeCount != want_count)
    {
        printf("vkmemtypes: %s: %u memory types, expected %u\n", name,
               memory_properties.memoryTypeCount, want_count);
        return 1;
    }
    if (device_local_only && (memory_properties.memoryTypes[0].propertyFlags !=
                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ||
                              memory_properties.memoryTypes[0].heapIndex != 0))
    {
        printf("vkmemtypes: %s: type 0 is not DEVICE_LOCAL alone on heap 0\n", name);
        status = 1;
    }
    if (memory_properties.memoryTypes[host_type].propertyFlags != ALL_FLAGS ||
        memory_properties.memoryTypes[host_type].heapIndex != 0)
    {
        printf("vkmemtypes: %s: type %u is not %#x on heap 0\n", name, host_type, ALL_FLAGS);
        status = 1;
    }
    if (!host_copy.identicalMemoryTypeRequirements != device_local_only)
    {
        printf("vkmemtypes: %s: identicalMemoryTypeRequirements is %u\n", name,
               host_copy.identicalMemoryTypeRequirements);
        status = 1;
    }

    if (!create_device() || !type_bits(&buffer_bits, &image_bits, &host_transfer_bits)) return 2;
    all = (1u << want_count) - 1;
    printf("vkmemtypes: %s: memoryTypeBits buffer %#x, image %#x, HOST_TRANSFER image %#x\n",
           name, buffer_bits, image_bits, host_transfer_bits);
    if (buffer_bits != all || image_bits != all || host_transfer_bits != (1u << host_type))
    {
        printf("vkmemtypes: %s: expected %#x for the buffer and the image and %#x for the "
               "HOST_TRANSFER image\n",
               name, all, 1u << host_type);
        status = 1;
    }

    if (device_local_only)
    {
        int copied = copy_through(0, host_type);
        if (copied == 2) return 2;
        if (copied) status = 1;
    }

    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    if (!status) printf("vkmemtypes: %s: ok\n", name);
    return status;
}

int main(int argc, char **argv)
{
    int status = 0, i, res;
    void *loader;
    static const struct
    {
        const char *application, *engine;
        bool device_local_only;
        uint32_t vendor;
    } engines[] = {
        { NULL, NULL, false, VENDOR_APPLE },
        { NULL, "idTech", true, VENDOR_APPLE },
        { NULL, "vkd3d", false, VENDOR_APPLE },
        { "Wolfenstein: Youngblood", "idTech", true, VENDOR_INTEL },
    };

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkmemtypes: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkmemtypes: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance)
    {
        printf("vkmemtypes: the loader has no vkCreateInstance\n");
        return 2;
    }

    /* A step that could not run stops the program; a failed check goes on to
     * the next engine, so the output shows all of them. */
    for (i = 0; i < (int)(sizeof(engines) / sizeof(engines[0])); i++)
    {
        res = check_engine(engines[i].application, engines[i].engine, engines[i].device_local_only,
                           engines[i].vendor);
        if (res == 2) return 2;
        if (res) status = 1;
    }
    return status;
}
