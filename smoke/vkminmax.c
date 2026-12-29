/*
 * vkminmax <libvulkan.1.dylib>: check KosmicKrisp's emulation of samplers with
 * a min or max reduction, which GPUs before Apple family 10 need: that it
 * reads the right values, and that it does not blow up the MSL text of a
 * shader with many samples, which took Metal many seconds to compile
 * (mach9 #725). KosmicKrisp has to give every shader the emulation once a
 * program enables the feature, as it learns of a sampler only later.
 *
 * Run with MESA_KK_DEBUG=emulate_minmax,msl, for the emulation on every GPU,
 * and with MESA_LOG_FILE set: KosmicKrisp writes every MSL text it makes into
 * that file. The compute pipeline of vkminmax.comp is created without and with
 * MORE_SAMPLES further samples, and the file may grow by at most
 * MAX_SAMPLE_BYTES more for each of them.
 *
 * Then one command buffer dispatches vkminmax.comp, which samples a 2D, a 2D
 * array, a 3D and a cube texture, and draws with vkminmax.frag, which has an
 * implicit LOD. It is recorded once and submitted once per reduction. Before
 * each submit the update-after-bind descriptors get a sampler with that
 * reduction. The first is the average. The samplers with a min and a max are
 * created by another thread, after the pipelines and after the first submit.
 * Each value has to be the average, minimum or maximum of the texels that the
 * filter gives a weight. A min and a max leave out a NaN, take an infinity,
 * and do not see either in a texel without a weight.
 *
 * Prints a line per result. Exits with 2 when it could not run, a missing
 * feature, a driver without the emulation and a failed setup, submit or wait
 * included, else with 1 when a value was wrong, else with 3 when the text of a
 * sample was too large, 0 otherwise. A watchdog ends a run that hangs with 2
 * after a few seconds. Build it against the Vulkan headers (-I) the loader was
 * built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "vkminmax.comp.h"
#include "vkminmax.frag.h"
#include "vkslowfs.vert.h"

#define SIDE 8         /* of mip 0 of each image */
#define TARGET 4       /* the side of the color attachment */
#define VALUES 7       /* values[] of vkminmax.comp */
#define MORE_SAMPLES 32 /* of vkminmax.comp */
#define KINDS 4
#define SPECIALS 3     /* rows of vkminmax.comp's specials */
/* A sample takes about 600 bytes with the emulation in a function. Written out
 * in each sample, it took 17 KB. */
#define MAX_SAMPLE_BYTES 2048
#define TOLERANCE 0.02f /* of an average, whose weights the GPU rounds */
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
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkCreateFence)                                                                               \
    X(vkResetFences)                                                                               \
    X(vkWaitForFences)                                                                             \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdCopyBufferToImage)                                                                      \
    X(vkCmdCopyImageToBuffer)                                                                      \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum reduction
{
    AVERAGE,
    MINIMUM,
    MAXIMUM,
    REDUCTIONS
};

static const struct
{
    const char *name;
    VkSamplerReductionMode mode;
} reductions[REDUCTIONS] = {
    { "average", VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE },
    { "minimum", VK_SAMPLER_REDUCTION_MODE_MIN },
    { "maximum", VK_SAMPLER_REDUCTION_MODE_MAX },
};

/* The images in the order of their bindings */
static const struct kind
{
    VkImageType type;
    VkImageViewType view;
    uint32_t mips, layers, depth;
    VkImageCreateFlags flags;
} kinds[KINDS] = {
    { VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D, 2, 1, 1, 0 },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 1, 3, 1, 0 },
    { VK_IMAGE_TYPE_3D, VK_IMAGE_VIEW_TYPE_3D, 1, 1, 4, 0 },
    { VK_IMAGE_TYPE_2D, VK_IMAGE_VIEW_TYPE_CUBE, 1, 6, 1, VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT },
};

struct output
{
    float values[VALUES];
    float unused;
    float more[4];
    float between[SPECIALS];
    float beside[SPECIALS];
    float pixels[TARGET][TARGET];
};

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t queue_family;
static VkBuffer texel_buffer, output_buffer;
static uint8_t *texels;
static struct output *output;
static VkImage images[KINDS], special_image, target;
static VkImageView views[KINDS], special_view, target_view;
static VkSampler samplers[REDUCTIONS];
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout pipeline_layout;
static VkPipeline compute, graphics;
static VkDescriptorSet set;
static VkCommandBuffer commands;
static VkFence fence;
static const char *log_path;

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkminmax: %s failed: %d\n", what, (int)result);
    return false;
}

static void watchdog(int sig)
{
    static const char message[] = "vkminmax: no result within the watchdog's limit\n";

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

/* The texel of an image, z being its depth slice or its layer */
static uint8_t texel(uint32_t kind, uint32_t mip, uint32_t x, uint32_t y, uint32_t z)
{
    return (uint8_t)((x * 73 + y * 151 + z * 47 + mip * 101 + kind * 31 + x * y * 19) % 251);
}

static bool create_device(void)
{
    VkPhysicalDeviceVulkan13Features features13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES
    };
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &features13
    };
    VkPhysicalDeviceFeatures2 features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                           .pNext = &features12 };
    VkPhysicalDeviceVulkan13Features enabled13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .dynamicRendering = VK_TRUE
    };
    VkPhysicalDeviceVulkan12Features enabled12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &enabled13,
        .descriptorBindingSampledImageUpdateAfterBind = VK_TRUE,
        .samplerFilterMinmax = VK_TRUE
    };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                .pNext = &enabled12,
                                .queueCreateInfoCount = 1,
                                .pQueueCreateInfos = &queue_info };
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    uint32_t count = 1, i;
    VkResult res;

    res = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res != VK_SUCCESS && res != VK_INCOMPLETE) || !count)
    {
        printf("vkminmax: no Vulkan device, result %d\n", (int)res);
        return false;
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkminmax: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    vkGetPhysicalDeviceFeatures2(physical, &features);
    if (!features12.samplerFilterMinmax ||
        !features12.descriptorBindingSampledImageUpdateAfterBind || !features13.dynamicRendering)
    {
        printf("vkminmax: the device lacks samplerFilterMinmax, "
               "descriptorBindingSampledImageUpdateAfterBind or dynamicRendering\n");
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
        printf("vkminmax: no queue family with graphics and compute\n");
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
        printf("vkminmax: no memory type with %#x\n", flags);
        return false;
    }
    info.memoryTypeIndex = i;
    return ok(vkAllocateMemory(device, &info, NULL, memory), "vkAllocateMemory");
}

static bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buffer,
                          void **mapped)
{
    VkBufferCreateInfo info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                .size = size,
                                .usage = usage };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateBuffer(device, &info, NULL, buffer), "vkCreateBuffer")) return false;
    vkGetBufferMemoryRequirements(device, *buffer, &req);
    return allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                    &memory) &&
           ok(vkBindBufferMemory(device, *buffer, memory, 0), "vkBindBufferMemory") &&
           ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, mapped), "vkMapMemory");
}

static bool create_image(const VkImageCreateInfo *info, VkImageViewType type, VkImage *image,
                         VkImageView *view)
{
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = type,
                                        .format = info->format,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                              info->mipLevels, 0,
                                                              info->arrayLayers } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    view_info.image = *image;
    return allocate(&req, 0, &memory) &&
           ok(vkBindImageMemory(device, *image, memory, 0), "vkBindImageMemory") &&
           ok(vkCreateImageView(device, &view_info, NULL, view), "vkCreateImageView");
}

static bool create_resources(void)
{
    VkImageCreateInfo info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                               .samples = VK_SAMPLE_COUNT_1_BIT };
    uint32_t i;

    if (!create_buffer((KINDS + 1) * 2 * 6 * SIDE * SIDE, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                       &texel_buffer, (void **)&texels) ||
        !create_buffer(sizeof(*output),
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                       &output_buffer, (void **)&output))
        return false;
    for (i = 0; i < KINDS; i++)
    {
        info.flags = kinds[i].flags;
        info.imageType = kinds[i].type;
        info.format = VK_FORMAT_R8_UNORM;
        info.extent = (VkExtent3D){ SIDE, SIDE, kinds[i].depth };
        info.mipLevels = kinds[i].mips;
        info.arrayLayers = kinds[i].layers;
        info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!create_image(&info, kinds[i].view, &images[i], &views[i])) return false;
    }
    info.flags = 0;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R16_SFLOAT;
    info.extent = (VkExtent3D){ SIDE, SIDE, 1 };
    info.mipLevels = info.arrayLayers = 1;
    if (!create_image(&info, VK_IMAGE_VIEW_TYPE_2D, &special_image, &special_view)) return false;
    info.format = VK_FORMAT_R32_SFLOAT;
    info.extent = (VkExtent3D){ TARGET, TARGET, 1 };
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    return create_image(&info, VK_IMAGE_VIEW_TYPE_2D, &target, &target_view);
}

static bool create_sampler(enum reduction reduction)
{
    VkSamplerReductionModeCreateInfo mode = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
        .reductionMode = reductions[reduction].mode
    };
    VkSamplerCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                 .pNext = &mode,
                                 .magFilter = VK_FILTER_LINEAR,
                                 .minFilter = VK_FILTER_LINEAR,
                                 .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                                 .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                 .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                 .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                 .maxLod = VK_LOD_CLAMP_NONE };

    return ok(vkCreateSampler(device, &info, NULL, &samplers[reduction]), "vkCreateSampler");
}

/* Returns NULL on failure */
static void *create_reducing_samplers(void *unused)
{
    (void)unused;
    return create_sampler(MINIMUM) && create_sampler(MAXIMUM) ? samplers : NULL;
}

static void write_samplers(enum reduction reduction)
{
    VkDescriptorImageInfo info = { .sampler = samplers[reduction],
                                   .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstSet = set,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                   .pImageInfo = &info };
    uint32_t i;

    for (i = 0; i <= KINDS; i++)
    {
        info.imageView = i < KINDS ? views[i] : special_view;
        write.dstBinding = i < KINDS ? i : KINDS + 1;
        vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    }
}

static bool create_set(void)
{
    VkDescriptorSetLayoutBinding bindings[KINDS + 2];
    VkDescriptorBindingFlags flags[KINDS + 2] = { 0 };
    VkDescriptorSetLayoutBindingFlagsCreateInfo flags_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = KINDS + 2,
        .pBindingFlags = flags
    };
    VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .pNext = &flags_info,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
        .bindingCount = KINDS + 2,
        .pBindings = bindings
    };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };
    VkDescriptorPoolSize sizes[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, KINDS + 1 },
                                      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 } };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                             .maxSets = 1,
                                             .poolSizeCount = 2,
                                             .pPoolSizes = sizes };
    VkDescriptorSetAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                          .descriptorSetCount = 1,
                                          .pSetLayouts = &set_layout };
    VkDescriptorBufferInfo buffer_info = { .buffer = output_buffer, .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .dstBinding = KINDS,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &buffer_info };
    uint32_t i;

    for (i = 0; i < KINDS + 2; i++)
    {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            i,
            i != KINDS ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            1, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, NULL
        };
        if (i != KINDS) flags[i] = VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
    }
    if (!ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout),
            "vkCreateDescriptorSetLayout") ||
        !ok(vkCreatePipelineLayout(device, &layout_info, NULL, &pipeline_layout),
            "vkCreatePipelineLayout") ||
        !ok(vkCreateDescriptorPool(device, &pool_info, NULL, &alloc.descriptorPool),
            "vkCreateDescriptorPool") ||
        !ok(vkAllocateDescriptorSets(device, &alloc, &set), "vkAllocateDescriptorSets"))
        return false;
    write.dstSet = set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

/* Sets *bytes to the size of the MSL text the pipeline was translated to */
static bool create_compute(VkShaderModule module, VkBool32 more, VkPipeline *pipeline,
                           uint64_t *bytes)
{
    VkSpecializationMapEntry entry = { .size = sizeof(more) };
    VkSpecializationInfo constants = { 1, &entry, sizeof(more), &more };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = module,
                   .pName = "main",
                   .pSpecializationInfo = &constants },
        .layout = pipeline_layout
    };
    struct stat before, after;

    if (stat(log_path, &before) != 0) before.st_size = 0;
    if (!ok(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, pipeline),
            "vkCreateComputePipelines"))
        return false;
    if (stat(log_path, &after) != 0 || after.st_size <= before.st_size)
    {
        printf("vkminmax: no MSL text in MESA_LOG_FILE %s\n", log_path);
        return false;
    }
    *bytes = (uint64_t)(after.st_size - before.st_size);
    return true;
}

static bool create_graphics(void)
{
    VkFormat format = VK_FORMAT_R32_SFLOAT;
    VkPipelineShaderStageCreateInfo stages[2] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .pName = "main" },
    };
    VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport viewport = { 0, 0, TARGET, TARGET, 0, 1 };
    VkRect2D scissor = { { 0, 0 }, { TARGET, TARGET } };
    VkPipelineViewportStateCreateInfo viewports = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .pViewports = &viewport,
        .scissorCount = 1,
        .pScissors = &scissor
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .lineWidth = 1.0f
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = VK_COLOR_COMPONENT_R_BIT };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment
    };
    VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format
    };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &vertex,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewports,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &multisample,
                                          .pColorBlendState = &blend,
                                          .layout = pipeline_layout };

    return create_module(vkslowfs_vert, sizeof(vkslowfs_vert), &stages[0].module) &&
           create_module(vkminmax_frag, sizeof(vkminmax_frag), &stages[1].module) &&
           ok(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &graphics),
              "vkCreateGraphicsPipelines");
}

static void image_barrier(VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                     .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT |
                                                      VK_ACCESS_MEMORY_WRITE_BIT,
                                     .oldLayout = from,
                                     .newLayout = to,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0,
                                                           VK_REMAINING_MIP_LEVELS, 0,
                                                           VK_REMAINING_ARRAY_LAYERS } };

    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
}

/* The half floats of special_image, at offset at of texel_buffer */
static void fill_specials(VkDeviceSize at)
{
    static const uint16_t specials[SPECIALS] = { 0x7e00, 0x7c00, 0xfc00 };
    VkBufferImageCopy region = { .bufferOffset = at,
                                 .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { SIDE, SIDE, 1 } };
    uint16_t *half = (uint16_t *)(texels + at);
    uint32_t i;

    for (i = 0; i < SIDE * SIDE; i++) half[i] = 0x3c00;
    for (i = 0; i < SPECIALS; i++) half[2 * i * SIDE] = specials[i];
    image_barrier(special_image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyBufferToImage(commands, texel_buffer, special_image, VK_IMAGE_LAYOUT_GENERAL, 1,
                           &region);
    image_barrier(special_image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
}

static void fill_images(void)
{
    uint32_t kind, mip, x, y, z, slices, side;
    VkDeviceSize at = 0;

    for (kind = 0; kind < KINDS; kind++)
    {
        image_barrier(images[kind], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        slices = kinds[kind].layers * kinds[kind].depth;
        for (mip = 0; mip < kinds[kind].mips; mip++)
        {
            VkBufferImageCopy region = {
                .bufferOffset = at,
                .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, kinds[kind].layers }
            };

            side = SIDE >> mip;
            region.imageExtent = (VkExtent3D){ side, side, kinds[kind].depth };
            for (z = 0; z < slices; z++)
                for (y = 0; y < side; y++)
                    for (x = 0; x < side; x++) texels[at++] = texel(kind, mip, x, y, z);
            vkCmdCopyBufferToImage(commands, texel_buffer, images[kind], VK_IMAGE_LAYOUT_GENERAL, 1,
                                   &region);
        }
        image_barrier(images[kind], VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    }
    fill_specials(at);
}

static bool record(void)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .queueFamilyIndex = queue_family };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                             .commandBufferCount = 1 };
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkRenderingAttachmentInfo attachment = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                             .imageView = target_view,
                                             .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                             .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                             .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { { 0, 0 }, { TARGET, TARGET } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &attachment };
    VkBufferImageCopy region = { .bufferOffset = offsetof(struct output, pixels),
                                 .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageExtent = { TARGET, TARGET, 1 } };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool),
            "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &commands), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &fence), "vkCreateFence") ||
        !ok(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer"))
        return false;
    fill_images();
    image_barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, compute);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &set,
                            0, NULL);
    vkCmdDispatch(commands, 1, 1, 1);
    vkCmdBeginRendering(commands, &rendering);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, graphics);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout, 0, 1, &set,
                            0, NULL);
    vkCmdDraw(commands, 3, 1, 0, 0);
    vkCmdEndRendering(commands);
    image_barrier(target, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    vkCmdCopyImageToBuffer(commands, target, VK_IMAGE_LAYOUT_GENERAL, output_buffer, 1, &region);
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                         1, &to_host, 0, NULL, 0, NULL);
    return ok(vkEndCommandBuffer(commands), "vkEndCommandBuffer");
}

static bool submit(enum reduction reduction)
{
    VkSubmitInfo info = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                          .commandBufferCount = 1,
                          .pCommandBuffers = &commands };

    write_samplers(reduction);
    memset(output, 0xff, sizeof(*output));
    return ok(vkQueueSubmit(queue, 1, &info, fence), "vkQueueSubmit") &&
           ok(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences") &&
           ok(vkResetFences(device, 1, &fence), "vkResetFences");
}

static uint32_t clamp_to(int value, uint32_t size)
{
    return value < 0 ? 0 : (uint32_t)value >= size ? size - 1 : (uint32_t)value;
}

/* What the filter reads from one mip at texel coordinates p. A z is between
 * two slices for a 3D image and a layer otherwise. */
static float reduce(enum reduction reduction, uint32_t kind, uint32_t mip, const float p[3])
{
    const uint32_t side = SIDE >> mip;
    const bool filter_z = kinds[kind].depth > 1;
    const int x = (int)floorf(p[0] - 0.5f), y = (int)floorf(p[1] - 0.5f);
    const int z = filter_z ? (int)floorf(p[2] - 0.5f) : (int)p[2];
    const float fx = p[0] - 0.5f - x, fy = p[1] - 0.5f - y, fz = filter_z ? p[2] - 0.5f - z : 0.0f;
    float average = 0.0f, low = 1.0f, high = 0.0f;
    int i;

    for (i = 0; i < 8; i++)
    {
        const float weight = (i & 1 ? fx : 1 - fx) * (i & 2 ? fy : 1 - fy) * (i & 4 ? fz : 1 - fz);
        const float value =
            texel(kind, mip, clamp_to(x + (i & 1), side), clamp_to(y + (i >> 1 & 1), side),
                  filter_z ? clamp_to(z + (i >> 2), kinds[kind].depth) : (uint32_t)z) / 255.0f;

        if (weight <= 0.0f) continue;
        average += weight * value;
        low = fminf(low, value);
        high = fmaxf(high, value);
    }
    return reduction == AVERAGE ? average : reduction == MINIMUM ? low : high;
}

/* The same for a LOD between mips 0 and 1 of the 2D image */
static float reduce_mips(enum reduction reduction, float u, float v, float lod)
{
    const float first = reduce(reduction, 0, 0, (float[3]){ u * SIDE, v * SIDE, 0 });
    const float second = reduce(reduction, 0, 1, (float[3]){ u * SIDE / 2, v * SIDE / 2, 0 });

    if (reduction == AVERAGE) return first + (second - first) * lod;
    return reduction == MINIMUM ? fminf(first, second) : fmaxf(first, second);
}

static bool check(enum reduction reduction, const char *what, float got, float want)
{
    if (fabsf(got - want) <= (reduction == AVERAGE ? TOLERANCE : 0.5f / 255.0f)) return true;
    printf("vkminmax: %s, %s: %g, expected %g\n", reductions[reduction].name, what, got, want);
    return false;
}

static bool check_specials(enum reduction reduction)
{
    static const char *const names[SPECIALS] = { "a NaN", "an infinity", "a negative infinity" };
    const float want[SPECIALS] = { 1.0f, reduction == MINIMUM ? 1.0f : INFINITY,
                                   reduction == MINIMUM ? -INFINITY : 1.0f };
    bool right = true;
    uint32_t i;

    for (i = 0; i < SPECIALS; i++)
    {
        if (output->between[i] == want[i] && output->beside[i] == 1.0f) continue;
        printf("vkminmax: %s, 1 and %s: %g, expected %g, and %g without a weight, expected 1\n",
               reductions[reduction].name, names[i], output->between[i], want[i], output->beside[i]);
        right = false;
    }
    return right;
}

static bool check_output(enum reduction reduction)
{
    static const char *const names[VALUES] = { "2D at LOD 0", "2D at LOD 0.5", "2D with an offset",
                                               "2D with a gradient", "2D array", "3D", "cube" };
    const float u = 0.3f, v = 0.6f, x = u * SIDE, y = v * SIDE;
    const float want[VALUES] = {
        reduce(reduction, 0, 0, (float[3]){ x, y, 0 }),
        reduce_mips(reduction, u, v, 0.5f),
        reduce(reduction, 0, 0, (float[3]){ x + 2, y - 1, 0 }),
        reduce_mips(reduction, u, v, log2f(1.5f)),
        reduce(reduction, 1, 0, (float[3]){ x, y, 2 }),
        reduce(reduction, 2, 0, (float[3]){ x, y, 0.4f * kinds[2].depth }),
        reduce(reduction, 3, 0, (float[3]){ x, y, 4 }),
    };
    bool right = true;
    uint32_t i, j;

    for (i = 0; i < VALUES; i++) right &= check(reduction, names[i], output->values[i], want[i]);
    for (j = 0; j < TARGET; j++)
        for (i = 0; i < TARGET; i++)
            right &= check(reduction, "a pixel with an implicit LOD", output->pixels[j][i],
                           reduce(reduction, 0, 1, (float[3]){ i + 0.75f, j + 0.75f, 0 }));
    if (reduction != AVERAGE) right &= check_specials(reduction);
    if (right) printf("vkminmax: %s: ok\n", reductions[reduction].name);
    return right;
}

/* Whether the MSL texts in the log have the emulation */
static bool is_emulated(void)
{
    FILE *file = fopen(log_path, "r");
    char line[4096];
    bool found = false;

    while (file && !found && fgets(line, sizeof(line), file))
        found = strstr(line, "kk_minmax_sample_") || strstr(line, "calculate_unclamped_lod");
    if (file) fclose(file);
    if (!found)
        printf("vkminmax: the shaders have no emulation, does the driver know "
               "MESA_KK_DEBUG=emulate_minmax?\n");
    return found;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkminmax",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    VkShaderModule module;
    VkPipeline large;
    uint64_t small_bytes, large_bytes, sample_bytes;
    pthread_t thread;
    bool right = true;
    void *loader, *created;
    int reduction;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 2)
    {
        printf("usage: %s <libvulkan.1.dylib>\n", argv[0]);
        return 2;
    }
    if (!(log_path = getenv("MESA_LOG_FILE")) || !getenv("MESA_KK_DEBUG"))
    {
        printf("vkminmax: run it with MESA_KK_DEBUG=emulate_minmax,msl and MESA_LOG_FILE set\n");
        return 2;
    }
    /* A disk hit logs no MSL text */
    if (setenv("MESA_SHADER_CACHE_DISABLE", "true", 1)) return 2;
    start_watchdog();
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("vkminmax: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    if (!get_instance_proc)
    {
        printf("vkminmax: %s has no vkGetInstanceProcAddr\n", argv[1]);
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    if (!create_instance || !ok(create_instance(&info, NULL, &instance), "vkCreateInstance"))
        return 2;
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name)))                                  \
    {                                                                                              \
        printf("vkminmax: the loader has no %s\n", #name);                                         \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    if (!create_device() || !create_resources() || !create_set() ||
        !create_module(vkminmax_comp, sizeof(vkminmax_comp), &module) ||
        !create_compute(module, VK_FALSE, &compute, &small_bytes) ||
        !create_compute(module, VK_TRUE, &large, &large_bytes) || !create_graphics() ||
        !is_emulated() || !create_sampler(AVERAGE) || !record())
        return 2;

    for (reduction = 0; reduction < REDUCTIONS; reduction++)
    {
        if (reduction == MINIMUM &&
            (pthread_create(&thread, NULL, create_reducing_samplers, NULL) ||
             pthread_join(thread, &created) || !created))
        {
            printf("vkminmax: the other thread could not create the samplers\n");
            return 2;
        }
        if (!submit(reduction)) return 2;
        right &= check_output(reduction);
    }

    sample_bytes = large_bytes > small_bytes ? (large_bytes - small_bytes) / MORE_SAMPLES : 0;
    printf("vkminmax: %llu bytes of MSL text per sample, the limit is %u: %s\n",
           (unsigned long long)sample_bytes, MAX_SAMPLE_BYTES,
           sample_bytes > MAX_SAMPLE_BYTES ? "FAIL" : "ok");
    return !right ? 1 : sample_bytes > MAX_SAMPLE_BYTES ? 3 : 0;
}
