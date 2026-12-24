/*
 * vktexelorder <libvulkan.1.dylib>: check that an invocation's atomics, stores
 * and reads of a texel keep their order. Metal does not order texture.write()
 * after an atomic on the texel, a read after an atomic, or an atomic or a write
 * after a read, nor does a threadgroup_barrier() without a scope, so
 * KosmicKrisp has to.
 *
 * Every texel gets an atomic with 5 and then a store of 2. The cases:
 *
 *   plain          both by one invocation, with nothing between them
 *   loop           both by one invocation, in two turns of a loop
 *   after-loop     both by one invocation, the atomics in a loop and the
 *                  stores after it
 *   store-first    both by one invocation in each turn of a loop, the store
 *                  first, and of what the atomic makes a 2
 *   read           both by one invocation, which then reads the texel and
 *                  stores that to the next one
 *   load-atomic, load-atomic-store
 *                  one invocation reads the texel, adds 2 to it or stores 2 to
 *                  it, and stores the sum of the value read and 2 to the next
 *                  texel: the read must not see what comes after it
 *   load-store     the same with a plain store, 8 texels for each invocation,
 *                  and the sum goes to the texel buffer for an image and to the
 *                  image for the texel buffer. In two descriptors the image is
 *                  read and stored to through indices of an array that the
 *                  compiler cannot tell are the same
 *   load-other-store
 *                  the same with an OpAtomicStore, 4 texels for each invocation,
 *                  and an atomic on another texel between the two that does not
 *                  use the value read: one that does would keep their order
 *   stores         the same as plain, and two stores to the texel next to it: a
 *                  store made atomic_store() is an atomic to the ones after it
 *   return         a store, and an atomic the invocation returns before
 *   discard        the same in a fragment shader, with a discard
 *   group-barrier  a control barrier with workgroup memory scope over images
 *                  and buffers between the two, which is what DXIL's
 *                  DeviceMemoryBarrierWithGroupSync() is in SPIR-V
 *   other-thread   the same, and another invocation of the group stores
 *   image-barrier-read
 *                  an atomic with 2, memoryBarrierImage(), and the same
 *                  invocation reads the texel and stores that to the next one
 *   image-barrier-other-read
 *                  the same with a barrier(), and another invocation of the
 *                  group reads
 *   image-barrier-store
 *                  memoryBarrierImage() and barrier() between the two, and
 *                  another invocation of the group stores
 *   store-barrier-store
 *                  an OpAtomicStore in place of the atomic, the barrier of
 *                  group-barrier, and another invocation of the group stores
 *   atomic-store   the store is an OpAtomicStore, which is what DXBC's
 *                  InterlockedExchange() with an unused result is in SPIR-V
 *   only-store     that store without an atomic, so the image is write-only
 *
 * They run on a 2D image and on a texel buffer of R32_UINT, and the plain
 * store also on a 2D image of R64_UINT: after a maximum, which Metal has, and
 * after an addition, which KosmicKrisp makes of a lock, a load and a store. In
 * other-image the store goes to another image than the atomic, through another
 * descriptor of one array, and that image has a color format and a R32_UINT
 * view: Metal's atomic_store() can fail on a texture not made for atomics. It
 * does on the R16_UINT one of return and discard. D3D lets a shader have such an
 * image where no atomic runs.
 *
 * Prints a line per case. Exits with 2 as soon as a case cannot run, a failed
 * setup, submit or wait included, or when the watchdog ends it, else with 1
 * when a case left another value than 2 in a texel, 0 otherwise. Build it
 * against the Vulkan headers (-I) the loader was built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

#include "vktexelorder.comp.h"
#include "vktexelorder.frag.h"
#include "vktexelorder.vert.h"

#define SIZE 256
#define TEXELS (SIZE * SIZE)
/* local_size_x and local_size_y of vktexelorder.comp, 1 where group_size() says so */
#define GROUP 8
#define ROUNDS 8
#define STAGES (VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT)
#define STORED 2
#define WAIT_NS 3000000000ull
/* For the setup and for each case. Above the wait, so work that does not end is
 * reported as such. */
#define WATCHDOG_SECONDS 5

#define ALL VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
#define ANY (VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT)

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateBufferView)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkDestroyPipeline)                                                                           \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkResetCommandBuffer)                                                                        \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdPipelineBarrier2)                                                                       \
    X(vkCmdFillBuffer)                                                                             \
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The constants of vktexelorder.comp, and DISCARD for vktexelorder.frag. */
enum
{
    GROUP_BARRIER,
    OTHER_THREAD,
    ATOMIC_STORE,
    ONLY_STORE,
    PLAIN,
    LOOP,
    AFTER_LOOP,
    STORE_FIRST,
    READ,
    RETURN,
    STORES,
    IMAGE_BARRIER_READ,
    IMAGE_BARRIER_OTHER_READ,
    IMAGE_BARRIER_STORE,
    STORE_BARRIER_STORE,
    LOAD_ATOMIC,
    LOAD_ATOMIC_STORE,
    LOAD_STORE,
    LOAD_OTHER_STORE,
    DISCARD
};
enum
{
    IMAGE,
    TEXEL_BUFFER,
    IMAGE_64_MAX,
    IMAGE_64_ADD,
    OTHER_IMAGE,
    HALF_IMAGE,
    TWO_DESCRIPTORS
};

/* The 64-bit additions are last: from the first pipeline with one on,
 * KosmicKrisp makes every 64-bit atomic with the lock. */
static const struct texel_case
{
    const char *name;
    uint32_t shape, kind;
} cases[] = {
    { "plain, image", PLAIN, IMAGE },
    { "plain, texel buffer", PLAIN, TEXEL_BUFFER },
    { "loop, image", LOOP, IMAGE },
    { "loop, texel buffer", LOOP, TEXEL_BUFFER },
    { "after-loop, image", AFTER_LOOP, IMAGE },
    { "store-first, image", STORE_FIRST, IMAGE },
    { "store-first, texel buffer", STORE_FIRST, TEXEL_BUFFER },
    { "stores, image", STORES, IMAGE },
    { "stores, texel buffer", STORES, TEXEL_BUFFER },
    { "read, image", READ, IMAGE },
    { "read, texel buffer", READ, TEXEL_BUFFER },
    { "load-atomic, image", LOAD_ATOMIC, IMAGE },
    { "load-atomic, texel buffer", LOAD_ATOMIC, TEXEL_BUFFER },
    { "load-atomic-store, image", LOAD_ATOMIC_STORE, IMAGE },
    { "load-atomic-store, texel buffer", LOAD_ATOMIC_STORE, TEXEL_BUFFER },
    { "load-store, image", LOAD_STORE, IMAGE },
    { "load-store, texel buffer", LOAD_STORE, TEXEL_BUFFER },
    { "load-store, two descriptors", LOAD_STORE, TWO_DESCRIPTORS },
    { "load-other-store, image", LOAD_OTHER_STORE, IMAGE },
    { "group-barrier, image", GROUP_BARRIER, IMAGE },
    { "group-barrier, texel buffer", GROUP_BARRIER, TEXEL_BUFFER },
    { "other-thread, image", OTHER_THREAD, IMAGE },
    { "other-thread, texel buffer", OTHER_THREAD, TEXEL_BUFFER },
    { "image-barrier-read, image", IMAGE_BARRIER_READ, IMAGE },
    { "image-barrier-read, texel buffer", IMAGE_BARRIER_READ, TEXEL_BUFFER },
    { "image-barrier-other-read, image", IMAGE_BARRIER_OTHER_READ, IMAGE },
    { "image-barrier-other-read, texel buffer", IMAGE_BARRIER_OTHER_READ, TEXEL_BUFFER },
    { "image-barrier-store, image", IMAGE_BARRIER_STORE, IMAGE },
    { "image-barrier-store, texel buffer", IMAGE_BARRIER_STORE, TEXEL_BUFFER },
    { "store-barrier-store, image", STORE_BARRIER_STORE, IMAGE },
    { "store-barrier-store, texel buffer", STORE_BARRIER_STORE, TEXEL_BUFFER },
    { "atomic-store, image", ATOMIC_STORE, IMAGE },
    { "atomic-store, texel buffer", ATOMIC_STORE, TEXEL_BUFFER },
    { "only-store, image", ONLY_STORE, IMAGE },
    { "only-store, texel buffer", ONLY_STORE, TEXEL_BUFFER },
    { "plain, other-image", PLAIN, OTHER_IMAGE },
    { "return, 16-bit image", RETURN, HALF_IMAGE },
    { "discard, 16-bit image", DISCARD, HALF_IMAGE },
    { "plain, 64-bit maximum", PLAIN, IMAGE_64_MAX },
    { "loop, 64-bit maximum", LOOP, IMAGE_64_MAX },
    { "plain, 64-bit addition", PLAIN, IMAGE_64_ADD },
    { "loop, 64-bit addition", LOOP, IMAGE_64_ADD },
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkCommandBuffer cmd;
static VkFence fence;
static VkShaderModule module, vertex, fragment;
static VkPipelineLayout pipeline_layout;
static VkDescriptorSet set;
/* A R32_UINT image, a R64_UINT image, a R8G8B8A8_UNORM image with a view of
 * R32_UINT and a R16_UINT image. */
enum
{
    NARROW,
    WIDE,
    COLOR,
    HALF,
    IMAGES
};
static VkImage images[IMAGES];
/* The texel buffer, and where an image is copied to. */
static VkBuffer texels;
static const void *map;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vktexelorder: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char text[] = "vktexelorder: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, text, sizeof(text) - 1);
    _exit(2);
}

static void start_watchdog(void)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
}

static bool allocate(VkMemoryRequirements req, VkMemoryPropertyFlags flags, VkDeviceMemory *out)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req.size };
    uint32_t i;

    for (i = 0; i < memory_properties.memoryTypeCount; i++)
        if ((req.memoryTypeBits & (1u << i)) &&
            (memory_properties.memoryTypes[i].propertyFlags & flags) == flags)
        {
            info.memoryTypeIndex = i;
            return ok(vkAllocateMemory(device, &info, NULL, out), "vkAllocateMemory");
        }
    printf("vktexelorder: no memory type with flags %#x in %#x\n", flags, req.memoryTypeBits);
    return false;
}

static bool create_device(void)
{
    static const char *const extensions[] = { VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME };
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT image_int64 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT
    };
    VkPhysicalDeviceVulkan13Features vulkan13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &image_int64
    };
    VkPhysicalDeviceVulkan12Features vulkan12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &vulkan13
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &vulkan12 };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &features,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info,
                                .enabledExtensionCount = 1,
                                .ppEnabledExtensionNames = extensions };
    VkQueueFamilyProperties families[16];
    VkPhysicalDeviceProperties props;
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vktexelorder: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vktexelorder: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    /* The device gets every feature it has. */
    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!features.features.shaderInt64 || !image_int64.shaderImageInt64Atomics ||
        !vulkan12.vulkanMemoryModel || !vulkan13.synchronization2 ||
        !features.features.fragmentStoresAndAtomics || !vulkan13.dynamicRendering ||
        !vulkan13.shaderDemoteToHelperInvocation)
    {
        printf("vktexelorder: the device lacks shaderInt64, shaderImageInt64Atomics, "
               "vulkanMemoryModel, synchronization2, fragmentStoresAndAtomics, dynamicRendering or "
               "shaderDemoteToHelperInvocation\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT &&
            families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
            break;
    if (i == count)
    {
        printf("vktexelorder: no queue family with graphics and compute\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool create_texels(VkBufferView *view)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = TEXELS * sizeof(uint64_t),
                                .usage = VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    VkBufferViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
                                         .format = VK_FORMAT_R32_UINT,
                                         .range = TEXELS * sizeof(uint32_t) };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &texels), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, texels, &req);
    view_info.buffer = texels;
    return allocate(req,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, texels, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&map), "vkMapMemory") &&
           ok(vkCreateBufferView(device, &view_info, NULL, view), "vkCreateBufferView");
}

static bool create_image(VkFormat format, VkFormat view_format, VkImage *image, VkImageView *view)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .flags = format == view_format ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT,
                               .imageType = VK_IMAGE_TYPE_2D,
                               .format = format,
                               .extent = { SIZE, SIZE, 1 },
                               .mipLevels = 1,
                               .arrayLayers = 1,
                               .samples = VK_SAMPLE_COUNT_1_BIT,
                               .tiling = VK_IMAGE_TILING_OPTIMAL,
                               .usage = VK_IMAGE_USAGE_STORAGE_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                               .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                               .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = view_format,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    view_info.image = *image;
    return allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &memory) &&
           ok(vkBindImageMemory(device, *image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, view), "vkCreateImageView");
}

/* The pipeline layout and its set, which every case uses. */
static bool create_set(const VkImageView views[IMAGES], VkBufferView buffer_view)
{
    VkDescriptorSetLayoutBinding bindings[] = {
        { 0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, STAGES, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1, STAGES, NULL },
        { 2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, STAGES, NULL },
        { 3, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3, STAGES, NULL },
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 4,
        .pBindings = bindings
    };
    VkPushConstantRange push = { STAGES, 0, 2 * sizeof(uint32_t) };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push
    };
    VkDescriptorPoolSize sizes[] = { { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 5 },
                                     { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = sizes };
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = 1,
                                          .pSetLayouts = &set_layout };
    VkDescriptorImageInfo narrow = { VK_NULL_HANDLE, views[NARROW], VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo wide = { VK_NULL_HANDLE, views[WIDE], VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo array[] = {
        narrow,
        { VK_NULL_HANDLE, views[COLOR], VK_IMAGE_LAYOUT_GENERAL },
        { VK_NULL_HANDLE, views[HALF], VK_IMAGE_LAYOUT_GENERAL }
    };
    VkWriteDescriptorSet writes[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 0,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = &narrow },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 1,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,
          .pTexelBufferView = &buffer_view },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 2,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = &wide },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 3,
          .descriptorCount = 3,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
          .pImageInfo = array },
    };
    uint32_t i;

    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &alloc.descriptorPool),
            "vkCreateDescriptorPool") ||
        !ok(vkAllocateDescriptorSets(device, &alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    for (i = 0; i < 4; i++)
        writes[i].dstSet = set;
    vkUpdateDescriptorSets(device, 4, writes, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *out)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, out), "vkCreateShaderModule");
}

static bool create_objects(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkBufferView buffer_view;
    VkImageView views[IMAGES];

    return ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
              "vkCreateCommandPool") &&
           ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") &&
           ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") &&
           create_module(vktexelorder_comp, sizeof(vktexelorder_comp), &module) &&
           create_module(vktexelorder_vert, sizeof(vktexelorder_vert), &vertex) &&
           create_module(vktexelorder_frag, sizeof(vktexelorder_frag), &fragment) &&
           create_texels(&buffer_view) &&
           create_image(VK_FORMAT_R32_UINT, VK_FORMAT_R32_UINT, &images[NARROW], &views[NARROW]) &&
           create_image(VK_FORMAT_R64_UINT, VK_FORMAT_R64_UINT, &images[WIDE], &views[WIDE]) &&
           create_image(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32_UINT, &images[COLOR],
                        &views[COLOR]) &&
           create_image(VK_FORMAT_R16_UINT, VK_FORMAT_R16_UINT, &images[HALF], &views[HALF]) &&
           create_set(views, buffer_view);
}

/* The pipeline of DISCARD, which draws to no attachment. */
static bool create_draw(VkPipeline *pipeline)
{
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment,
          .pName = "main" }
    };
    const VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    const VkViewport viewport = { 0, 0, SIZE, SIZE, 0, 1 };
    const VkRect2D scissor = { { 0, 0 }, { SIZE, SIZE } };
    const VkPipelineViewportStateCreateInfo view = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .cullMode = VK_CULL_MODE_NONE,
        .lineWidth = 1.0f
    };
    const VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &view,
        .pRasterizationState = &raster,
        .pMultisampleState = &samples,
        .layout = pipeline_layout
    };

    return ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateGraphicsPipelines");
}

/* Whether an invocation has 8 rows, and what it reads goes to the other of the
 * image and the texel buffer. */
static bool keeps_reads(const struct texel_case *c)
{
    return c->shape == LOAD_STORE || c->shape == LOAD_OTHER_STORE;
}

/* Metal lost these most in groups of one thread. */
static uint32_t group_size(const struct texel_case *c)
{
    return c->shape == STORES || keeps_reads(c) ? 1 : GROUP;
}

static uint32_t rows(const struct texel_case *c)
{
    return keeps_reads(c) ? SIZE / 8 : SIZE;
}

static bool create_pipeline(const struct texel_case *c, VkPipeline *pipeline)
{
    VkSpecializationMapEntry entries[] = { { 0, 0, sizeof(uint32_t) },
                                           { 1, sizeof(uint32_t), sizeof(uint32_t) },
                                           { 2, 2 * sizeof(uint32_t), sizeof(uint32_t) } };
    uint32_t constants[] = { c->shape, c->kind, group_size(c) };
    VkSpecializationInfo special = { 3, entries, sizeof(constants), constants };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = module,
                   .pName = "main",
                   .pSpecializationInfo = &special },
        .layout = pipeline_layout
    };

    if (c->shape == DISCARD) return create_draw(pipeline);
    return ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
              "vkCreateComputePipelines");
}

/* Everything before it is done and visible after it. The images go to
 * VK_IMAGE_LAYOUT_GENERAL, and what they hold is kept unless <discard>. */
static void barrier(bool discard)
{
    VkMemoryBarrier2 memory = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = ALL,
                                .srcAccessMask = ANY,
                                .dstStageMask = ALL | VK_PIPELINE_STAGE_2_HOST_BIT,
                                .dstAccessMask = ANY | VK_ACCESS_2_HOST_READ_BIT };
    const VkImageMemoryBarrier2 layout = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = ALL,
        .srcAccessMask = ANY,
        .dstStageMask = ALL,
        .dstAccessMask = ANY,
        .oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkImageMemoryBarrier2 layouts[IMAGES];
    VkDependencyInfo dep = { .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                             .memoryBarrierCount = 1,
                             .pMemoryBarriers = &memory,
                             .imageMemoryBarrierCount = IMAGES,
                             .pImageMemoryBarriers = layouts };
    uint32_t i;

    for (i = 0; i < IMAGES; i++)
    {
        layouts[i] = layout;
        layouts[i].image = images[i];
    }
    vkCmdPipelineBarrier2(cmd, &dep);
}

/* The stored value of texel <i> in the mapped buffer. */
static uint64_t stored_value(uint32_t kind, uint32_t i)
{
    switch (kind)
    {
    case IMAGE_64_MAX:
    case IMAGE_64_ADD:
        return ((const uint64_t *)map)[i];
    case HALF_IMAGE:
        return ((const uint16_t *)map)[i];
    default:
        return ((const uint32_t *)map)[i];
    }
}

/* One round of <c>: the texels set to 0, the dispatch or draw, and the texels in the
 * mapped buffer. Adds the ones that do not hold STORED to <wrong>. */
static bool run_round(const struct texel_case *c, VkPipeline pipeline, uint32_t *wrong)
{
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                       .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &cmd };
    VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { SIZE, SIZE, 1 } };
    VkClearColorValue black = { .uint32 = { 0 } };
    static const uint32_t written[] = { [IMAGE] = NARROW,      [TEXEL_BUFFER] = NARROW,
                                        [IMAGE_64_MAX] = WIDE, [IMAGE_64_ADD] = WIDE,
                                        [OTHER_IMAGE] = COLOR, [HALF_IMAGE] = HALF,
                                        [TWO_DESCRIPTORS] = NARROW };
    const VkImage image = images[written[c->kind]];
    const VkPipelineBindPoint point = c->shape == DISCARD ? VK_PIPELINE_BIND_POINT_GRAPHICS
                                                          : VK_PIPELINE_BIND_POINT_COMPUTE;
    const VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                        .renderArea = { { 0, 0 }, { SIZE, SIZE } },
                                        .layerCount = 1 };
    const uint32_t constants[] = { 0, 1 };
    const bool in_buffer = (c->kind == TEXEL_BUFFER) != keeps_reads(c);
    uint32_t i;

    if (!ok(vkResetCommandBuffer(cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    barrier(true);
    vkCmdFillBuffer(cmd, texels, 0, VK_WHOLE_SIZE, 0);
    vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &range);
    barrier(false);
    vkCmdBindPipeline(cmd, point, pipeline);
    vkCmdBindDescriptorSets(cmd, point, pipeline_layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, pipeline_layout, STAGES, 0, sizeof(constants), constants);
    if (c->shape == DISCARD)
    {
        vkCmdBeginRendering(cmd, &rendering);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
    }
    else
        vkCmdDispatch(cmd, SIZE / group_size(c), rows(c) / group_size(c), 1);
    barrier(false);
    if (!in_buffer)
    {
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, texels, 1, &region);
        barrier(false);
    }
    if (!ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") ||
        !ok(vkResetFences(device, 1, &fence), "vkResetFences") ||
        !ok(vkQueueSubmit(queue, 1, &info, fence), "vkQueueSubmit") ||
        !ok(vkWaitForFences(device, 1, &fence, VK_TRUE, WAIT_NS), "vkWaitForFences"))
        return false;
    for (i = 0; i < TEXELS; i++)
        *wrong += stored_value(c->kind, i) != STORED;
    return true;
}

/* Returns 0 when every texel of every round held STORED, 1 when one did not,
 * 2 when the case could not run. */
static int run_case(const struct texel_case *c)
{
    uint32_t wrong = 0, round;
    VkPipeline pipeline;

    if (!create_pipeline(c, &pipeline)) return 2;
    for (round = 0; round < ROUNDS; round++)
        if (!run_round(c, pipeline, &wrong)) return 2;
    vkDestroyPipeline(device, pipeline, NULL);
    if (!wrong)
    {
        printf("vktexelorder: %s: ok\n", c->name);
        return 0;
    }
    printf("vktexelorder: %s: %u of %u texels do not hold the stored value\n", c->name, wrong,
           ROUNDS * TEXELS);
    return 1;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vktexelorder",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    int status = 0;
    void *loader;
    size_t i;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vktexelorder: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vktexelorder: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vktexelorder: the loader has no %s\n", #name);                                     \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_objects()) return 2;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        int result;

        alarm(WATCHDOG_SECONDS);
        result = run_case(&cases[i]);

        if (result == 2) return 2;
        if (result == 1) status = 1;
    }
    return status;
}
