/*
 * vkmiplod <libvulkan.1.dylib>: check that a sampler with a nearest mip filter
 * takes the upper of two equally near mips, and that a LOD query in a compute
 * shader agrees with it. D3D needs that rounding. Vulkan allows both, and
 * Metal takes the lower mip, so KosmicKrisp adds a step to the sampler's LOD
 * bias and LOD clamps and takes it out of the queries again.
 *
 * One dispatch of vkmiplod.comp on an image whose mip m holds m, through the
 * samplers below: without a bias, with one, and with LOD clamps halfway
 * between two mips and on a mip. A result per sampler:
 *
 *   samples  the mip read at each LOD in steps of 1/64
 *   queries  the level and the LOD that textureQueryLod answers at LOD 0, 2, 4
 *
 * Prints a line per result. Exits with 2 when it could not run, a missing
 * feature and a failed setup, submit or wait included, else with 1 when a
 * result was wrong, 0 otherwise. A watchdog ends a run that hangs with 2 after
 * a few seconds. Build it against the Vulkan headers (-I) the loader was built
 * with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vkmiplod.comp.h"

#define SIDE 64
#define MIPS 7
#define LODS 448   /* mips[] of vkmiplod.comp */
#define QUERIES 3  /* queries[] of vkmiplod.comp */
#define SAMPLERS 4 /* images[] of vkmiplod.comp */
#define WATCHDOG_SECONDS 5
#define FENCE_TIMEOUT_NS 3000000000ull

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceFeatures2)                                                                \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkCreateImageView)                                                                           \
    X(vkCreateSampler)                                                                             \
    X(vkAllocateMemory)                                                                            \
    X(vkBindBufferMemory)                                                                          \
    X(vkBindImageMemory)                                                                           \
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
    X(vkCmdClearColorImage)                                                                        \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

static const struct sampler
{
    const char *name;
    float bias, min_lod, max_lod;
} samplers[SAMPLERS] = {
    { "no bias", 0.0f, 0.0f, VK_LOD_CLAMP_NONE },
    { "a bias of 0.75", 0.75f, 0.0f, VK_LOD_CLAMP_NONE },
    { "clamps of 0.5 and 2.5", 0.0f, 0.5f, 2.5f },
    { "clamps of 1 and 3", 0.0f, 1.0f, 3.0f },
};

struct output
{
    float mips[LODS][SAMPLERS];
    float queries[QUERIES][SAMPLERS][2];
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkBuffer buffer;
static struct output *output;
static VkImage image;
static VkPipelineLayout pipeline_layout;
static VkPipeline pipeline;
static VkDescriptorSet set;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkmiplod: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkmiplod: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static void start_watchdog(void)
{
    struct sigaction action = { .sa_handler = watchdog };

    sigemptyset(&action.sa_mask);
    sigaction(SIGALRM, &action, NULL);
    alarm(WATCHDOG_SECONDS);
}

static bool create_device(void)
{
    static const char *const extension = VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &derivatives };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &derivatives,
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
        printf("vkmiplod: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkmiplod: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!derivatives.computeDerivativeGroupQuads)
    {
        printf("vkmiplod: the device lacks derivatives in compute shaders\n");
        return false;
    }
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (i = 0; i < count; i++)
        if ((families[i].queueFlags & (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT)) ==
            (VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT))
            break;
    if (i == count)
    {
        printf("vkmiplod: no queue family with graphics and compute\n");
        return false;
    }
    queue_family = queue_info.queueFamilyIndex = i;
    if (!ok(vkCreateDevice(physical, &info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, queue_family, 0, &queue);
    return true;
}

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags,
                     VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                  .allocationSize = req->size };
    VkPhysicalDeviceMemoryProperties types;
    uint32_t i;

    vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (i = 0; i < types.memoryTypeCount; i++)
        if ((req->memoryTypeBits & (1u << i)) &&
            (types.memoryTypes[i].propertyFlags & flags) == flags)
            break;
    if (i == types.memoryTypeCount)
    {
        printf("vkmiplod: no memory type with %#x\n", flags);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, memory), "vkAllocateMemory");
}

/* The mapped output buffer, filled with a value no result has. */
static bool create_buffer(void)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = sizeof(*output),
                                .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, &buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                  &memory) ||
        !ok(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&output), "vkMapMemory"))
        return false;
    memset(output, 0xff, sizeof(*output));
    return true;
}

/* The image and its view with each of the samplers. */
static bool create_images(VkDescriptorImageInfo infos[SAMPLERS])
{
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = VK_FORMAT_R32_SFLOAT,
                                     .extent = { SIDE, SIDE, 1 },
                                     .mipLevels = MIPS,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .usage = VK_IMAGE_USAGE_SAMPLED_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_R32_SFLOAT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, MIPS, 0,
                                                              1 } };
    VkSamplerCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                 .magFilter = VK_FILTER_NEAREST,
                                 .minFilter = VK_FILTER_NEAREST,
                                 .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                 .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                 .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                 .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE };
    VkMemoryRequirements req;
    VkDeviceMemory memory;
    VkImageView view;
    uint32_t i;

    if (!ok(vkCreateImage(device, &image_info, NULL, &image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, image, &req);
    if (!allocate(&req, 0, &memory) ||
        !ok(vkBindImageMemory(device, image, memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = image;
    if (!ok(vkCreateImageView(device, &view_info, NULL, &view), "vkCreateImageView")) return false;
    for (i = 0; i < SAMPLERS; i++)
    {
        info.mipLodBias = samplers[i].bias;
        info.minLod = samplers[i].min_lod;
        info.maxLod = samplers[i].max_lod;
        infos[i].imageView = view;
        infos[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (!ok(vkCreateSampler(device, &info, NULL, &infos[i].sampler), "vkCreateSampler"))
            return false;
    }
    return true;
}

static bool create_pipeline(void)
{
    VkDescriptorSetLayoutBinding bindings[2] = {
        { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SAMPLERS, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
        { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings
    };
    VkDescriptorSetLayout set_layout;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, SAMPLERS },
                                      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = 1,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = sizes };
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = 1,
                                          .pSetLayouts = &set_layout };
    VkDescriptorImageInfo image_infos[SAMPLERS];
    VkDescriptorBufferInfo buffer_info = { .buffer = buffer, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet writes[2] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .descriptorCount = SAMPLERS,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
          .pImageInfo = image_infos },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
          .dstBinding = 1,
          .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .pBufferInfo = &buffer_info },
    };
    VkShaderModuleCreateInfo module_info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                             .codeSize = sizeof(vkmiplod_comp),
                                             .pCode = vkmiplod_comp };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" },
    };

    if (!create_images(image_infos) ||
        !ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &alloc.descriptorPool),
            "vkCreateDescriptorPool") ||
        !ok(vkAllocateDescriptorSets(device, &alloc, &set), "vkAllocateDescriptorSets") ||
        !ok(vkCreateShaderModule(device, &module_info, NULL, &info.stage.module),
            "vkCreateShaderModule"))
        return false;
    writes[0].dstSet = writes[1].dstSet = set;
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    info.layout = pipeline_layout;
    return ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
              "vkCreateComputePipelines");
}

/* Clears mip m of the image to m and leaves the image in the general layout. */
static void fill_image(VkCommandBuffer cmd)
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                     .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, MIPS, 0,
                                                           1 } };
    uint32_t m;

    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, NULL, 0, NULL, 1, &barrier);
    for (m = 0; m < MIPS; m++)
    {
        VkClearColorValue color = { .float32 = { (float)m } };
        VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, m, 1, 0, 1 };

        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &color, 1, &range);
    }
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
}

static bool dispatch(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkCommandBuffer cmd;
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &cmd };
    VkFence fence;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer"))
        return false;
    fill_image(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set, 0,
                            NULL);
    vkCmdDispatch(cmd, 1, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &barrier, 0, NULL, 0, NULL);
    return ok(vkEndCommandBuffer(cmd), "vkEndCommandBuffer") &&
           ok(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences");
}

/* The mip a sampler has to read at a LOD, the upper one of two equally near. */
static float mip_at(const struct sampler *sampler, float lod)
{
    float clamped = fminf(fmaxf(lod + sampler->bias, sampler->min_lod), sampler->max_lod);

    return fminf(floorf(clamped + 0.5f), MIPS - 1);
}

static bool check_samples(uint32_t s)
{
    unsigned wrong = 0;
    uint32_t i;

    for (i = 0; i < LODS; i++)
    {
        float lod = i / 64.0f, want = mip_at(&samplers[s], lod), got = output->mips[i][s];

        if (got != want && !wrong++)
            printf("vkmiplod: samples, %s: mip %g at LOD %g, expected %g\n", samplers[s].name, got,
                   lod, want);
    }
    if (wrong)
        printf("vkmiplod: samples, %s: %u of %u wrong\n", samplers[s].name, wrong, LODS);
    else
        printf("vkmiplod: samples, %s: ok\n", samplers[s].name);
    return !wrong;
}

static bool check_queries(uint32_t s)
{
    bool right = true;
    uint32_t q;

    for (q = 0; q < QUERIES; q++)
    {
        const float *got = output->queries[q][s];
        float lod = 2.0f * q, want[2] = { mip_at(&samplers[s], lod), lod + samplers[s].bias };

        if (got[0] == want[0] && fabsf(got[1] - want[1]) <= 1.0f / 64) continue;
        printf("vkmiplod: queries, %s: (%g, %g) at LOD %g, expected (%g, %g)\n", samplers[s].name,
               got[0], got[1], lod, want[0], want[1]);
        right = false;
    }
    if (right) printf("vkmiplod: queries, %s: ok\n", samplers[s].name);
    return right;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkmiplod",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    bool right = true;
    void *loader;
    uint32_t s;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkmiplod: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkmiplod: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkmiplod: the loader has no %s\n", #name);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_buffer() || !create_pipeline() || !dispatch()) return 2;
    for (s = 0; s < SAMPLERS; s++)
    {
        right &= check_samples(s);
        right &= check_queries(s);
    }
    return right ? 0 : 1;
}
