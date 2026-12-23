/*
 * vksparsealias <libvulkan.1.dylib>: check that what the GPU writes through
 * one sparse image reads back through another one on the same memory.
 *
 * Both images are R32_SFLOAT, 256x256, created alike with sparse residency
 * and bound to the same memory. The first one gets a background and 64
 * rectangles with values of their own. After a full barrier the second one is
 * copied to a buffer. On an M5 Max with macOS 27.3, Metal textures that share
 * sparse pages do not read each other's allowGPUOptimizedContents, so
 * KosmicKrisp has to create these without it.
 *
 *   one image  a render pass writes the image the copy reads: the control
 *   target     a render pass writes the first image
 *   texture    a copy writes it; the images are no render targets
 *
 * The images have VK_IMAGE_CREATE_SPARSE_ALIASED_BIT, as vkd3d-proton creates
 * D3D12 reserved textures, or in the "alias bit" cases
 * VK_IMAGE_CREATE_ALIAS_BIT, which promises the same for two images that are
 * created and bound alike. Those run first: KosmicKrisp's barriers cover
 * aliases once the device has had an image that may be one.
 *
 * Prints a line per case and exits with 1 when a texel is wrong, else 2 when
 * a case could not run, 0 otherwise. alarm() ends a run that hangs. Build it
 * against the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define SIZE 256u
#define RECTS 64u
#define WATCHDOG_SECONDS 5

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceFeatures)                                                                 \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkQueueBindSparse)                                                                           \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkQueueSubmit)                                                                               \
    X(vkQueueWaitIdle)                                                                             \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdClearAttachments)                                                                       \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdFillBuffer)                                                                             \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImageToBuffer)
#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#define CHECK(call)                                                                                \
    do {                                                                                           \
        VkResult result_ = (call);                                                                 \
        if (result_ != VK_SUCCESS) {                                                               \
            printf("vksparsealias: %s: %d\n", #call, result_);                                     \
            exit(2);                                                                               \
        }                                                                                          \
    } while (0)

static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;

static VkDeviceMemory allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags)
{
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; i++) {
        if (!(req->memoryTypeBits & (1u << i)) ||
            (memory_properties.memoryTypes[i].propertyFlags & flags) != flags)
            continue;
        VkMemoryAllocateInfo info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req->size, i };
        VkDeviceMemory memory;
        CHECK(vkAllocateMemory(device, &info, NULL, &memory));
        return memory;
    }
    printf("vksparsealias: no memory type\n");
    exit(2);
}

static float rect_value(uint32_t i) { return (float)(i + 1) / 128.0f; }

/* The rectangle i: 13x9 texels in a cell of 32x32, not aligned to 8. */
static VkRect2D rect_of(uint32_t i)
{
    return (VkRect2D){ { (int32_t)(i % 8 * 32 + 3), (int32_t)(i / 8 * 32 + 5) }, { 13, 9 } };
}

static float expected(uint32_t x, uint32_t y)
{
    uint32_t i = y / 32 * 8 + x / 32;
    VkRect2D r = rect_of(i);
    bool in = x >= (uint32_t)r.offset.x && x < (uint32_t)r.offset.x + r.extent.width &&
              y >= (uint32_t)r.offset.y && y < (uint32_t)r.offset.y + r.extent.height;
    return in ? rect_value(i) : 0.75f;
}

static void full_barrier(VkCommandBuffer cmd, uint32_t count, const VkImage *images)
{
    VkImageMemoryBarrier2 layouts[2];
    VkMemoryBarrier2 all = { VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                             NULL,
                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                             VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                             VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                             VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT };
    for (uint32_t i = 0; i < count; i++)
        layouts[i] = (VkImageMemoryBarrier2){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = all.srcStageMask,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = all.dstAccessMask,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = images[i],
            .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        };
    VkDependencyInfo info = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                              .memoryBarrierCount = 1,
                              .pMemoryBarriers = &all,
                              .imageMemoryBarrierCount = count,
                              .pImageMemoryBarriers = layouts };
    vkCmdPipelineBarrier2(cmd, &info);
}

/* Clear the image to the background and the rectangles to their values. */
static void draw(VkCommandBuffer cmd, VkImage image)
{
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .image = image,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_R32_SFLOAT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkImageView view;
    CHECK(vkCreateImageView(device, &view_info, NULL, &view));
    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                             .clearValue.color.float32 = { 0.75f } };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &attachment };
    vkCmdBeginRendering(cmd, &rendering);
    for (uint32_t i = 0; i < RECTS; i++) {
        VkClearAttachment clear = { VK_IMAGE_ASPECT_COLOR_BIT, 0, { .color.float32 = { rect_value(i) } } };
        VkClearRect rect = { rect_of(i), 0, 1 };
        vkCmdClearAttachments(cmd, 1, &clear, 1, &rect);
    }
    vkCmdEndRendering(cmd);
}

/* The number of wrong texels of one case. */
static uint32_t run(const char *name, VkImageCreateFlags flag, bool alias, bool render)
{
    VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT | VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT | flag,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R32_SFLOAT,
        .extent = { SIZE, SIZE, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 (render ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                         : VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
    };
    VkImage images[2];
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkMemoryRequirements req;
    for (uint32_t i = 0; i < 2; i++) {
        CHECK(vkCreateImage(device, &image_info, NULL, &images[i]));
        vkGetImageMemoryRequirements(device, images[i], &req);
        if (i == 0)
            memory = allocate(&req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkSparseImageMemoryBind bind = { .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 },
                                         .extent = { SIZE, SIZE, 1 },
                                         .memory = memory };
        VkSparseImageMemoryBindInfo binds = { images[i], 1, &bind };
        VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                                  .imageBindCount = 1,
                                  .pImageBinds = &binds };
        CHECK(vkQueueBindSparse(queue, 1, &info, VK_NULL_HANDLE));
        CHECK(vkQueueWaitIdle(queue));
    }

    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = SIZE * SIZE * sizeof(float),
                                       .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkBuffer buffer;
    CHECK(vkCreateBuffer(device, &buffer_info, NULL, &buffer));
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkDeviceMemory host = allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkBindBufferMemory(device, buffer, host, 0));
    float *texels;
    CHECK(vkMapMemory(device, host, 0, VK_WHOLE_SIZE, 0, (void **)&texels));

    for (uint32_t y = 0; y < SIZE; y++)
        for (uint32_t x = 0; x < SIZE; x++)
            texels[y * SIZE + x] = render ? -1.0f : expected(x, y);

    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .commandPool = pool,
                                             .commandBufferCount = 1 };
    VkCommandBuffer cmd;
    CHECK(vkAllocateCommandBuffers(device, &cmd_info, &cmd));
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    CHECK(vkBeginCommandBuffer(cmd, &begin));
    full_barrier(cmd, 2, images);
    VkBufferImageCopy copy = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                               .imageExtent = { SIZE, SIZE, 1 } };
    if (render) {
        draw(cmd, images[0]);
    } else {
        vkCmdCopyBufferToImage(cmd, buffer, images[0], VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
        full_barrier(cmd, 0, NULL);
        vkCmdFillBuffer(cmd, buffer, 0, VK_WHOLE_SIZE, 0);
    }
    full_barrier(cmd, 0, NULL);
    vkCmdCopyImageToBuffer(cmd, images[alias], VK_IMAGE_LAYOUT_GENERAL, buffer, 1, &copy);
    full_barrier(cmd, 0, NULL);
    CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    CHECK(vkQueueWaitIdle(queue));

    uint32_t wrong = 0;
    for (uint32_t y = 0; y < SIZE; y++)
        for (uint32_t x = 0; x < SIZE; x++)
            wrong += texels[y * SIZE + x] != expected(x, y);
    printf("vksparsealias: %-18s %s, %u of %u texels wrong\n", name, wrong ? "FAIL" : "ok", wrong,
           SIZE * SIZE);
    return wrong;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    alarm(WATCHDOG_SECONDS);
    void *lib = argc == 2 ? dlopen(argv[1], RTLD_NOW) : NULL;
    if (!lib) {
        printf("usage: vksparsealias <libvulkan.1.dylib>\n");
        return 2;
    }
    PFN_vkGetInstanceProcAddr get = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                           .pApplicationInfo = &app };
    VkInstance instance;
    CHECK(create(&instance_info, NULL, &instance));
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get(instance, #name))) {                                              \
        printf("vksparsealias: no " #name "\n");                                                   \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)

    uint32_t count = 1;
    VkPhysicalDevice physical;
    VkResult result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    VkPhysicalDeviceFeatures have = { 0 };
    if ((result == VK_SUCCESS || result == VK_INCOMPLETE) && count)
        vkGetPhysicalDeviceFeatures(physical, &have);
    if (!have.sparseBinding || !have.sparseResidencyImage2D || !have.sparseResidencyAliased) {
        printf("vksparsealias: no device with aliased sparse images\n");
        return 2;
    }
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);

    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .sparseBinding = VK_TRUE,
                                          .sparseResidencyImage2D = VK_TRUE,
                                          .sparseResidencyAliased = VK_TRUE };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &features13,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info,
                                       .pEnabledFeatures = &features };
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device));
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    CHECK(vkCreateCommandPool(device, &pool_info, NULL, &pool));

    const VkImageCreateFlags alias = VK_IMAGE_CREATE_ALIAS_BIT;
    const VkImageCreateFlags sparse = VK_IMAGE_CREATE_SPARSE_ALIASED_BIT;
    uint32_t wrong = run("alias bit, texture", alias, true, false);
    wrong += run("alias bit, target", alias, true, true);
    wrong += run("one image", sparse, false, true);
    wrong += run("target", sparse, true, true);
    wrong += run("texture", sparse, true, false);
    return wrong ? 1 : 0;
}
