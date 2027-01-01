/*
 * vkpostpone <libvulkan.1.dylib>: check that the pipelines a program creates
 * right before it draws with them compile side by side on KosmicKrisp.
 *
 * Zink creates the pipeline of a GL program at the first draw and draws with it
 * at once. When the draw waits for the compile, the next pipeline is not
 * created before this one is ready, and the first frame of a level compiles one
 * pipeline after the other (mach9 #725). KosmicKrisp puts off the commands
 * after an unfinished pipeline to vkEndCommandBuffer.
 *
 * The program puts itself in front of Metal's compiler and holds the compiles of
 * its own pipelines until a command buffer is recorded. KosmicKrisp compiles
 * shaders of its own as well, whenever it likes: they pass and do not count. A
 * case creates up to PIPELINES pipelines, each right before the command that uses
 * it, and counts how many were compiled when the recording ends, which has to be
 * none, and how many then compile at the same time, which has to be all. A driver
 * that waits in the draw gets its compile after HOLD_SECONDS and a wrong count.
 * Each command changes the same value, and the result depends on their order.
 * Cases:
 *
 *   compute     dispatches with barriers. The push constants are overwritten and
 *               the template of the push descriptors is destroyed after each call.
 *   render      draws in one render pass, which starts with a draw with a
 *               finished pipeline. The viewport, the blend constants and an
 *               occlusion query are from before the first unfinished pipeline.
 *   secondary   a command buffer that waits for a pipeline executes a secondary
 *               one with another unfinished pipeline.
 *   refused     Metal refuses one pipeline: only its draw is missing, and
 *               vkEndCommandBuffer succeeds, as with finished pipelines.
 *   reset       a command buffer that waits for a pipeline is reset and recorded
 *               again with finished ones. The first commands leave no trace.
 *
 * Prints one line per result and ends after the first case that is wrong. A
 * watchdog ends the program after WATCHDOG_SECONDS. Exits with 2 when it cannot
 * run or its watchdog fires, 1 when a case is wrong, 0 otherwise. The program
 * always ends with _exit, without vkDestroyDevice.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vkpostpone.comp.h"
#include "vkpostpone.frag.h"
#include "vkslowfs.vert.h"

#define WATCHDOG_SECONDS 50
/* How long a compile is held when nothing lets it go, and how long the program
 * waits for compiles to arrive or to end */
#define HOLD_SECONDS 20
/* KosmicKrisp compiles on all CPUs but one in eight, so four need four CPUs */
#define PIPELINES 4
/* How the constant of the shaders begins in their MSL */
#define OWN_CONSTANT @"7.2525"
#define SIZE 16
#define FENCE_TIMEOUT_NS 5000000000ull

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorUpdateTemplate)                                                            \
    X(vkDestroyDescriptorUpdateTemplate)                                                           \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkCreateBuffer)                                                                              \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkBindBufferMemory)                                                                          \
    X(vkCreateImage)                                                                               \
    X(vkGetImageMemoryRequirements)                                                                \
    X(vkBindImageMemory)                                                                           \
    X(vkCreateImageView)                                                                           \
    X(vkCreateQueryPool)                                                                           \
    X(vkGetQueryPoolResults)                                                                       \
    X(vkAllocateMemory)                                                                            \
    X(vkMapMemory)                                                                                 \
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
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdPushDescriptorSetWithTemplateKHR)                                                       \
    X(vkCmdDispatch)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdSetViewport)                                                                            \
    X(vkCmdSetBlendConstants)                                                                      \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdResetQueryPool)                                                                         \
    X(vkCmdBeginQuery)                                                                             \
    X(vkCmdEndQuery)                                                                               \
    X(vkCmdExecuteCommands)                                                                        \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

/* The compiles of the program's own pipelines, on whichever of KosmicKrisp's
 * threads */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static struct
{
    bool hold;
    bool refuse; /* the next compile that starts */
    int waiting; /* held right now */
    int most;    /* held at the same time */
    int done;
    bool gave_up; /* a compile was held for HOLD_SECONDS */
} compiles;

/* The key of a library whose text has OWN_CONSTANT */
static const char own_library;

/* KosmicKrisp compiles a render pipeline that Metal refused once more, without
 * indirect command buffers, on the same thread */
static _Thread_local bool refuse_again;

static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout layout;
static VkShaderModule compute_module, vertex_module, fragment_module;
static VkCommandBuffer primary, secondary;
static VkFence fence;
static VkBuffer buffer;
static volatile void *words;
static VkImage image;
static VkImageView view;
static VkQueryPool query_pool;
static uint32_t next_value = 1;

static void watchdog(int sig)
{
    static const char message[] = "vkpostpone: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

/* Ends the program when a call fails that no case is about */
static void must(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return;
    printf("vkpostpone: %s failed: %d\n", what, (int)result);
    _exit(2);
}
#define MUST(call) must(call, #call)

static struct timespec in_seconds(int seconds)
{
    struct timespec time;

    clock_gettime(CLOCK_REALTIME, &time);
    time.tv_sec += seconds;
    return time;
}

/* One compile of a pipeline with this function in it */
static id compile(MTL4FunctionDescriptor *function, NSError **error, id (^real)(void))
{
    bool refused = refuse_again;
    id result;

    if (!objc_getAssociatedObject(((MTL4LibraryFunctionDescriptor *)function).library, &own_library)) return real();

    refuse_again = false;
    pthread_mutex_lock(&lock);
    if (compiles.refuse)
    {
        compiles.refuse = false;
        refused = refuse_again = true;
    }
    if (compiles.hold)
    {
        const struct timespec end = in_seconds(HOLD_SECONDS);

        if (++compiles.waiting > compiles.most) compiles.most = compiles.waiting;
        pthread_cond_broadcast(&changed);
        while (compiles.hold && !pthread_cond_timedwait(&changed, &lock, &end)) {}
        if (compiles.hold)
        {
            /* A call waits for this one. The others need not be held any more. */
            compiles.gave_up = true;
            compiles.hold = false;
            pthread_cond_broadcast(&changed);
        }
        compiles.waiting--;
    }
    pthread_mutex_unlock(&lock);

    result = refused ? nil : real();
    if (refused && error)
        *error = [NSError errorWithDomain:MTLLibraryErrorDomain
                                     code:MTLLibraryErrorCompileFailure
                                 userInfo:@{NSLocalizedDescriptionKey : @"This pipeline is not supported."}];
    if (!refuse_again)
    {
        pthread_mutex_lock(&lock);
        compiles.done++;
        pthread_cond_broadcast(&changed);
        pthread_mutex_unlock(&lock);
    }
    return result;
}

typedef id __attribute__((ns_returns_retained)) (*library_call)(id, SEL, id, NSError **);
typedef id __attribute__((ns_returns_retained)) (*pipeline_call)(id, SEL, id, id, NSError **);

static void replace(Class class, SEL name, id (^make)(IMP))
{
    Method method = class_getInstanceMethod(class, name);

    if (!method)
    {
        printf("vkpostpone: Metal's compiler has no %s\n", sel_getName(name));
        _exit(2);
    }
    method_setImplementation(method, imp_implementationWithBlock(make(method_getImplementation(method))));
}

static void replace_compiler(void)
{
    id<MTLDevice> metal = MTLCreateSystemDefaultDevice();
    id<MTL4Compiler> compiler = [metal newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:nil];
    Class class = object_getClass(compiler);
    SEL library = @selector(newLibraryWithDescriptor:error:);
    SEL compute = @selector(newComputePipelineStateWithDescriptor:compilerTaskOptions:error:);
    SEL render = @selector(newRenderPipelineStateWithDescriptor:compilerTaskOptions:error:);

    if (!compiler)
    {
        printf("vkpostpone: no Metal 4 compiler\n");
        _exit(2);
    }
    replace(class, library, ^id(IMP old) {
        return ^id __attribute__((ns_returns_retained))(id self, MTL4LibraryDescriptor *descriptor,
                                                        NSError *__autoreleasing *error) {
            id result = ((library_call)old)(self, library, descriptor, error);

            if (result && [descriptor.source containsString:OWN_CONSTANT])
                objc_setAssociatedObject(result, &own_library, @YES, OBJC_ASSOCIATION_RETAIN);
            return result;
        };
    });
    replace(class, compute, ^id(IMP old) {
        return ^id __attribute__((ns_returns_retained))(id self, MTL4ComputePipelineDescriptor *descriptor, id options,
                                                        NSError *__autoreleasing *error) {
            return compile(descriptor.computeFunctionDescriptor, error,
                           ^id { return ((pipeline_call)old)(self, compute, descriptor, options, error); });
        };
    });
    replace(class, render, ^id(IMP old) {
        return ^id __attribute__((ns_returns_retained))(id self, MTL4RenderPipelineDescriptor *descriptor, id options,
                                                        NSError *__autoreleasing *error) {
            return compile(descriptor.fragmentFunctionDescriptor, error,
                           ^id { return ((pipeline_call)old)(self, render, descriptor, options, error); });
        };
    });
}

static void hold(void)
{
    pthread_mutex_lock(&lock);
    compiles.hold = true;
    compiles.gave_up = false;
    compiles.most = compiles.done = 0;
    pthread_mutex_unlock(&lock);
}

static void let_go(void)
{
    pthread_mutex_lock(&lock);
    compiles.hold = false;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
}

/* Waits for that many compiles that are done */
static void wait_for_done(int count)
{
    const struct timespec end = in_seconds(HOLD_SECONDS);

    pthread_mutex_lock(&lock);
    while (compiles.done < count && !pthread_cond_timedwait(&changed, &lock, &end)) {}
    if (compiles.done < count)
    {
        printf("vkpostpone: no compile of a pipeline of the program was seen\n");
        _exit(2);
    }
    pthread_mutex_unlock(&lock);
}

/* Waits for that many compiles that are held, unless a call has waited for one:
 * then they will not meet. They arrive within HOLD_SECONDS of the first, which
 * gives up after that. */
static void wait_for_held(int count)
{
    const struct timespec end = in_seconds(HOLD_SECONDS);

    pthread_mutex_lock(&lock);
    while (compiles.waiting < count && !compiles.gave_up && !pthread_cond_timedwait(&changed, &lock, &end)) {}
    pthread_mutex_unlock(&lock);
}

/* After the recording: nothing may be compiled yet, and then all pipelines
 * have to be on their way at once. Lets them go. */
static bool side_by_side(const char *name, int count)
{
    int done, most;

    pthread_mutex_lock(&lock);
    done = compiles.done;
    pthread_mutex_unlock(&lock);
    wait_for_held(count);
    pthread_mutex_lock(&lock);
    most = compiles.most;
    pthread_mutex_unlock(&lock);
    let_go();
    printf("vkpostpone: %s: %d of %d compiled while recording, %d at the same time: %s\n", name, done, count, most,
           !done && most == count ? "ok" : "wrong");
    return !done && most == count;
}

static void create_device(const char *path)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                           .pApplicationInfo = &app };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan13Features features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                  .dynamicRendering = VK_TRUE };
    VkPhysicalDeviceFeatures core = { .occlusionQueryPrecise = VK_TRUE };
    const char *extension = VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME;
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &features,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info,
                                       .enabledExtensionCount = 1,
                                       .ppEnabledExtensionNames = &extension,
                                       .pEnabledFeatures = &core };
    void *library = dlopen(path, RTLD_NOW);
    PFN_vkGetInstanceProcAddr get;
    VkPhysicalDevice physical;
    VkInstance instance;
    uint32_t count = 1;
    VkResult result;

    if (!library)
    {
        printf("vkpostpone: %s\n", dlerror());
        _exit(2);
    }
    get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
    MUST(((PFN_vkCreateInstance)get(NULL, "vkCreateInstance"))(&instance_info, NULL, &instance));
#define LOAD(name) name = (PFN_##name)get(instance, #name);
    FUNCS(LOAD)
#undef LOAD
    result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !count)
    {
        printf("vkpostpone: no Vulkan device, result %d\n", (int)result);
        _exit(2);
    }
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    MUST(vkCreateDevice(physical, &device_info, NULL, &device));
    vkGetDeviceQueue(device, 0, 0, &queue);
}

static VkShaderModule create_module(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };
    VkShaderModule module;

    MUST(vkCreateShaderModule(device, &info, NULL, &module));
    return module;
}

static VkDeviceMemory allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req->size };
    VkDeviceMemory memory;

    while (info.memoryTypeIndex < memory_properties.memoryTypeCount &&
           (!(req->memoryTypeBits & (1u << info.memoryTypeIndex)) ||
            (memory_properties.memoryTypes[info.memoryTypeIndex].propertyFlags & flags) != flags))
        info.memoryTypeIndex++;
    MUST(vkAllocateMemory(device, &info, NULL, &memory));
    return memory;
}

static void create_objects(void)
{
    const VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(float) };
    VkDescriptorSetLayoutBinding binding = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                             .descriptorCount = 1,
                                             .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                 .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR,
                                                 .bindingCount = 1,
                                                 .pBindings = &binding };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout,
                                               .pushConstantRangeCount = 1,
                                               .pPushConstantRanges = &push };
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = 256,
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = VK_FORMAT_R16G16B16A16_SFLOAT,
                                     .extent = { SIZE, SIZE, 1 },
                                     .mipLevels = 1,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = image_info.format,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkQueryPoolCreateInfo query_info = { .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                         .queryType = VK_QUERY_TYPE_OCCLUSION,
                                         .queryCount = 1 };
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    MUST(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout));
    MUST(vkCreatePipelineLayout(device, &layout_info, NULL, &layout));
    compute_module = create_module(vkpostpone_comp, sizeof(vkpostpone_comp));
    vertex_module = create_module(vkslowfs_vert, sizeof(vkslowfs_vert));
    fragment_module = create_module(vkpostpone_frag, sizeof(vkpostpone_frag));

    MUST(vkCreateBuffer(device, &buffer_info, NULL, &buffer));
    vkGetBufferMemoryRequirements(device, buffer, &req);
    memory = allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    MUST(vkBindBufferMemory(device, buffer, memory, 0));
    MUST(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&words));

    MUST(vkCreateImage(device, &image_info, NULL, &image));
    vkGetImageMemoryRequirements(device, image, &req);
    MUST(vkBindImageMemory(device, image, allocate(&req, 0), 0));
    view_info.image = image;
    MUST(vkCreateImageView(device, &view_info, NULL, &view));

    MUST(vkCreateQueryPool(device, &query_info, NULL, &query_pool));
    MUST(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool));
    MUST(vkAllocateCommandBuffers(device, &cmd_info, &primary));
    cmd_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    MUST(vkAllocateCommandBuffers(device, &cmd_info, &secondary));
    MUST(vkCreateFence(device, &fence_info, NULL, &fence));
}

static VkPipeline create_compute(uint32_t value)
{
    VkSpecializationMapEntry entry = { .size = sizeof(value) };
    VkSpecializationInfo special = { 1, &entry, sizeof(value), &value };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = compute_module,
                   .pName = "main",
                   .pSpecializationInfo = &special },
        .layout = layout,
    };
    VkPipeline pipeline;

    MUST(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline));
    return pipeline;
}

/* Adds its color to the target's times the blend constant */
static VkPipeline create_render(uint32_t value)
{
    VkSpecializationMapEntry entry = { .size = sizeof(value) };
    VkSpecializationInfo special = { 1, &entry, sizeof(value), &value };
    VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vertex_module,
          .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fragment_module,
          .pName = "main",
          .pSpecializationInfo = &special },
    };
    const VkFormat format = VK_FORMAT_R16G16B16A16_SFLOAT;
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .colorAttachmentCount = 1,
                                                .pColorAttachmentFormats = &format };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkRect2D scissor = { .extent = { SIZE, SIZE } };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                   .viewportCount = 1,
                                                   .scissorCount = 1,
                                                   .pScissors = &scissor };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1
    };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState attachment = { .blendEnable = VK_TRUE,
                                                       .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                                       .dstColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR,
                                                       .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                       .dstAlphaBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA,
                                                       .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                  .attachmentCount = 1,
                                                  .pAttachments = &attachment };
    const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_BLEND_CONSTANTS };
    VkPipelineDynamicStateCreateInfo dynamic = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                 .dynamicStateCount = 2,
                                                 .pDynamicStates = dynamics };
    VkGraphicsPipelineCreateInfo info = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                          .pNext = &rendering,
                                          .stageCount = 2,
                                          .pStages = stages,
                                          .pVertexInputState = &input,
                                          .pInputAssemblyState = &assembly,
                                          .pViewportState = &viewport,
                                          .pRasterizationState = &raster,
                                          .pMultisampleState = &samples,
                                          .pColorBlendState = &blend,
                                          .pDynamicState = &dynamic,
                                          .layout = layout };
    VkPipeline pipeline;

    MUST(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline));
    return pipeline;
}

static VkPipeline finished(VkPipeline (*create)(uint32_t), uint32_t value)
{
    VkPipeline pipeline;
    int done;

    pthread_mutex_lock(&lock);
    done = compiles.done;
    pthread_mutex_unlock(&lock);
    pipeline = create(value);
    wait_for_done(done + 1);
    usleep(20000); /* KosmicKrisp has to hear of it */
    return pipeline;
}

static void begin(VkCommandBuffer cmd)
{
    VkCommandBufferInheritanceInfo inheritance = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO };
    VkCommandBufferBeginInfo info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
                                      .pInheritanceInfo = &inheritance };

    MUST(vkBeginCommandBuffer(cmd, &info));
}

static void end_and_run(void)
{
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &primary };

    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0, NULL);
    MUST(vkEndCommandBuffer(primary));
    MUST(vkResetFences(device, 1, &fence));
    MUST(vkQueueSubmit(queue, 1, &submit, fence));
    MUST(vkWaitForFences(device, 1, &fence, VK_TRUE, FENCE_TIMEOUT_NS));
}

/* The barriers keep the writes of values that nothing reads, or so it seems */
static void push(VkCommandBuffer cmd, float add)
{
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(add), &add);
    add = -1000.0f;
    __asm__ volatile("" : : "r"(&add) : "memory");
}

/* A dispatch that doubles the word and adds value and add */
static void dispatch(VkCommandBuffer cmd, VkPipeline pipeline, float add)
{
    VkDescriptorUpdateTemplateEntry entry = { .descriptorCount = 1,
                                              .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
    VkDescriptorUpdateTemplateCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO,
        .descriptorUpdateEntryCount = 1,
        .pDescriptorUpdateEntries = &entry,
        .templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR,
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE,
        .pipelineLayout = layout,
    };
    VkMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT };
    VkDescriptorBufferInfo range = { buffer, 0, VK_WHOLE_SIZE };
    VkDescriptorUpdateTemplate template;

    MUST(vkCreateDescriptorUpdateTemplate(device, &info, NULL, &template));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdPushDescriptorSetWithTemplateKHR(cmd, template, layout, 0, &range);
    vkDestroyDescriptorUpdateTemplate(device, template, NULL);
    memset(&range, 0xff, sizeof(range));
    __asm__ volatile("" : : "r"(&range) : "memory");
    push(cmd, add);
    vkCmdDispatch(cmd, 1, 1, 1);
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                         &barrier, 0, NULL, 0, NULL);
}

static bool value_is(const char *name, double got, double want)
{
    const bool right = got == want;

    printf("vkpostpone: %s: %g, expected %g: %s\n", name, got, want, right ? "ok" : "wrong");
    return right;
}

static bool check_compute(void)
{
    double want = 0;
    bool right;

    *(volatile float *)words = 0;
    hold();
    begin(primary);
    for (int i = 0; i < PIPELINES; i++)
    {
        const uint32_t value = next_value++;

        dispatch(primary, create_compute(value), (float)i);
        want = want * 2 + value + i;
    }
    right = side_by_side("compute", PIPELINES);
    end_and_run();
    return value_is("compute, the word", *(volatile float *)words, want) && right;
}

static bool check_secondary(void)
{
    double want = 0;
    uint32_t value;
    bool right;

    *(volatile float *)words = 0;
    hold();
    begin(primary);
    value = next_value++;
    dispatch(primary, create_compute(value), 1);
    want = want * 2 + value + 1;

    begin(secondary);
    value = next_value++;
    dispatch(secondary, create_compute(value), 2);
    want = want * 2 + value + 2;
    MUST(vkEndCommandBuffer(secondary));
    vkCmdExecuteCommands(primary, 1, &secondary);

    value = next_value++;
    dispatch(primary, create_compute(value), 3);
    want = want * 2 + value + 3;
    right = side_by_side("secondary", 3);
    end_and_run();
    return value_is("secondary, the word", *(volatile float *)words, want) && right;
}

static void begin_pass(void)
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                     .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkRenderingAttachmentInfo color = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                        .imageView = view,
                                        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                        .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingInfo rendering = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = { .extent = { SIZE, SIZE } },
                                  .layerCount = 1,
                                  .colorAttachmentCount = 1,
                                  .pColorAttachments = &color };
    VkViewport viewport = { .width = SIZE, .height = SIZE, .maxDepth = 1 };
    float constants[4] = { 2, 2, 2, 2 };

    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    vkCmdResetQueryPool(primary, query_pool, 0, 1);
    vkCmdBeginRendering(primary, &rendering);
    vkCmdSetViewport(primary, 0, 1, &viewport);
    vkCmdSetBlendConstants(primary, constants);
    vkCmdBeginQuery(primary, query_pool, 0, VK_QUERY_CONTROL_PRECISE_BIT);
}

static void draw(VkPipeline pipeline, float add)
{
    vkCmdBindPipeline(primary, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    push(primary, add);
    vkCmdDraw(primary, 3, 1, 0, 0);
}

static void end_pass(void)
{
    VkImageMemoryBarrier barrier = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                     .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                     .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                     .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                     .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                     .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                     .image = image,
                                     .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageOffset = { SIZE / 2, SIZE / 2, 0 },
                                 .imageExtent = { 1, 1, 1 } };

    vkCmdEndQuery(primary, query_pool, 0);
    vkCmdEndRendering(primary);
    vkCmdPipelineBarrier(primary, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         NULL, 0, NULL, 1, &barrier);
    vkCmdCopyImageToBuffer(primary, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
}

/* The pixel and the samples that passed of the pass that ran last */
static bool pass_is(const char *name, double want, int draws)
{
    uint64_t passed = 0;
    char what[64];
    bool right;

    MUST(vkGetQueryPoolResults(device, query_pool, 0, 1, sizeof(passed), &passed, sizeof(passed),
                               VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    snprintf(what, sizeof(what), "%s, the pixel", name);
    right = value_is(what, *(volatile __fp16 *)words, want);
    snprintf(what, sizeof(what), "%s, the query", name);
    return value_is(what, (double)passed, draws * SIZE * SIZE) && right;
}

static bool check_render(void)
{
    const uint32_t first = next_value++;
    VkPipeline pipeline = finished(create_render, first);
    double want = first + 0.5;
    bool right;

    hold();
    begin(primary);
    begin_pass();
    draw(pipeline, 0.5f);
    for (int i = 0; i < PIPELINES; i++)
    {
        const uint32_t value = next_value++;

        draw(create_render(value), (float)i);
        want = want * 2 + value + i;
    }
    end_pass();
    right = side_by_side("render", PIPELINES);
    end_and_run();
    return pass_is("render", want, PIPELINES + 1) && right;
}

static void refuse_next(void)
{
    pthread_mutex_lock(&lock);
    compiles.refuse = true;
    pthread_mutex_unlock(&lock);
}

static bool check_refused(void)
{
    uint32_t values[3];
    VkPipeline pipelines[3];
    double want;
    bool right;

    for (int i = 0; i < 3; i++) values[i] = next_value++;
    hold();
    begin(primary);
    begin_pass();
    pipelines[0] = create_render(values[0]);
    draw(pipelines[0], 0);
    wait_for_held(1);
    refuse_next();
    pipelines[1] = create_render(values[1]);
    draw(pipelines[1], 0);
    wait_for_held(2);
    pipelines[2] = create_render(values[2]);
    draw(pipelines[2], 0);
    end_pass();
    right = side_by_side("refused", 3);
    end_and_run();
    want = values[0] * 2.0 + values[2];
    right = pass_is("refused", want, 2) && right;

    /* The same pipelines, which are finished now */
    begin(primary);
    begin_pass();
    for (int i = 0; i < 3; i++) draw(pipelines[i], 0);
    end_pass();
    end_and_run();
    return pass_is("refused, finished pipelines", want, 2) && right;
}

static bool check_reset(void)
{
    const uint32_t value = next_value++;
    VkPipeline ready = finished(create_compute, value);

    *(volatile float *)words = 0;
    hold();
    begin(primary);
    dispatch(primary, create_compute(next_value++), 1);
    MUST(vkResetCommandBuffer(primary, 0));
    let_go();
    begin(primary);
    dispatch(primary, ready, 3);
    end_and_run();
    return value_is("reset, the word", *(volatile float *)words, value + 3);
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
        bool right;

        if (argc != 2)
        {
            printf("usage: vkpostpone <libvulkan.1.dylib>\n");
            return 2;
        }
        setvbuf(stdout, NULL, _IONBF, 0);
        signal(SIGALRM, watchdog);
        alarm(WATCHDOG_SECONDS);
        replace_compiler();
        create_device(argv[1]);
        create_objects();

        right = check_compute() && check_render() && check_secondary() && check_refused() && check_reset();
        _exit(right ? 0 : 1);
    }
}
