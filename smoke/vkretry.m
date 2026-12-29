/*
 * vkretry <libvulkan.1.dylib>: check what KosmicKrisp does when Metal's
 * compiler service is interrupted.
 *
 * All compiles of a process share the service. A shader that crashes it
 * interrupts the ones beside it, and Metal gives a compile up after four
 * interruptions, so pipelines failed that have nothing wrong with them
 * (mach9 #450). KosmicKrisp tries an interrupted compile once more while no
 * other compile runs.
 *
 * The program puts itself in front of the three methods of Metal's compiler
 * that KosmicKrisp calls and answers some calls with Metal's error for an
 * interruption. No shader here crashes the service. KosmicKrisp compiles on
 * threads of its own, also after the create call has returned, and leaves out
 * the draws and dispatches of a pipeline Metal refused. So a case creates one
 * pipeline, runs it once and looks at what it wrote. Cases:
 *
 *   library, compute, render   the first call is interrupted: the pipeline
 *                              runs, after one more call. A render pipeline
 *                              still supports indirect command buffers, which
 *                              KosmicKrisp does without after other errors.
 *   crasher                    every call is interrupted: the pipeline does
 *                              not run after two calls, nor after one when it
 *                              is created again. The same shader with another
 *                              workgroup size or color format, interrupted
 *                              once, runs after two.
 *   refused                    another error: no second call. After an
 *                              interruption one, and one more when the same
 *                              pipeline is interrupted again.
 *   alone                      three threads and the main one create and run
 *                              pipelines all the time. No call runs beside a
 *                              retry, and all pipelines run.
 *
 * Prints one line per case. A watchdog ends the program after 8 s. Exits
 * with 2 when it cannot run or its watchdog fires, 1 when a case is wrong, 0
 * otherwise. The program always ends with _exit, without vkDestroyDevice.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vkretry.comp.h"
#include "vkretry.frag.h"
#include "vkslowfs.vert.h"

#define WATCHDOG_SECONDS 8
#define THREADS 3
#define ROUNDS 20
#define SIZE 16
#define FENCE_TIMEOUT_NS 3000000000ull

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceMemoryProperties)                                                         \
    X(vkCreateDevice)                                                                              \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)                                                                   \
    X(vkDestroyPipeline)                                                                           \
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
    X(vkCmdDispatch)                                                                               \
    X(vkCmdBeginRendering)                                                                         \
    X(vkCmdDraw)                                                                                   \
    X(vkCmdEndRendering)                                                                           \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdCopyImageToBuffer)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum kind { LIBRARY, COMPUTE, RENDER, KINDS };

/* What the next calls get, whichever of KosmicKrisp's threads makes them, and
 * how many there were. */
static pthread_mutex_t next_lock = PTHREAD_MUTEX_INITIALIZER;
static struct
{
    int interrupt[KINDS]; /* calls to interrupt */
    bool refuse;          /* fail pipelines with another error */
    int calls[KINDS];
    bool indirect;        /* the last render pipeline was for indirect command buffers */
} next;

/* With watch set, whether this thread's calls are a retry: KosmicKrisp makes
 * it on the thread of the interrupted call, with a library first. */
static _Thread_local bool retrying;

static atomic_int running, retries, beside;
static atomic_bool watch;
static atomic_bool retry_runs, stop;
static atomic_uint next_value = 1;

static VkPhysicalDeviceMemoryProperties memory_properties;
static VkDevice device;
static VkQueue queue;
static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static VkDescriptorPool descriptor_pool;
static VkDescriptorSetLayout set_layout;
static VkPipelineLayout layout;
static uint32_t workgroup_size = 1;
static VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
static VkShaderModule compute_module, vertex_module, fragment_module;

static void watchdog(int sig)
{
    static const char message[] = "vkretry: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static bool ok(VkResult result, const char *what)
{
    if (result == VK_SUCCESS) return true;
    printf("vkretry: %s failed: %d\n", what, (int)result);
    return false;
}

static id failure(NSError **error, NSString *text)
{
    if (error)
        *error = [NSError errorWithDomain:MTLLibraryErrorDomain
                                     code:MTLLibraryErrorCompileFailure
                                 userInfo:@{NSLocalizedDescriptionKey : text}];
    return nil;
}

/* One call of the driver into the compiler. */
static id call(enum kind kind, NSError **error, id (^real)(void))
{
    const bool retry = retrying;
    bool interrupt, refuse;
    id result;

    pthread_mutex_lock(&next_lock);
    next.calls[kind]++;
    interrupt = next.interrupt[kind] > 0 && !retry;
    if (interrupt) next.interrupt[kind]--;
    refuse = next.refuse && kind != LIBRARY;
    pthread_mutex_unlock(&next_lock);

    if (kind != LIBRARY) retrying = interrupt && atomic_load(&watch);
    if (interrupt)
        return failure(error, @"Compilation failed due to an interrupted connection: "
                              @"XPC_ERROR_CONNECTION_INTERRUPTED. This error occurred after "
                              @"multiple retries.");
    if (refuse) return failure(error, @"This pipeline is not supported.");

    if (atomic_fetch_add(&running, 1) && retry) atomic_fetch_add(&beside, 1);
    if (atomic_load(&retry_runs)) atomic_fetch_add(&beside, 1);
    if (retry)
    {
        if (kind != LIBRARY) atomic_fetch_add(&retries, 1);
        atomic_store(&retry_runs, true);
        usleep(2000);
    }
    result = real();
    if (retry) atomic_store(&retry_runs, false);
    atomic_fetch_sub(&running, 1);
    return result;
}

static void replace(Class class, SEL name, id (^make)(IMP))
{
    Method method = class_getInstanceMethod(class, name);

    if (!method)
    {
        printf("vkretry: Metal's compiler has no %s\n", sel_getName(name));
        _exit(2);
    }
    method_setImplementation(method, imp_implementationWithBlock(make(method_getImplementation(method))));
}

typedef id __attribute__((ns_returns_retained)) (*library_call)(id, SEL, id, NSError **);
typedef id __attribute__((ns_returns_retained)) (*pipeline_call)(id, SEL, id, id, NSError **);

static void replace_pipeline(Class class, SEL name, enum kind kind)
{
    replace(class, name, ^id(IMP old) {
        return ^id __attribute__((ns_returns_retained))(id self, id descriptor, id options, NSError *__autoreleasing *error) {
            if (kind == RENDER)
            {
                pthread_mutex_lock(&next_lock);
                next.indirect = ((MTL4RenderPipelineDescriptor *)descriptor).supportIndirectCommandBuffers ==
                                MTL4IndirectCommandBufferSupportStateEnabled;
                pthread_mutex_unlock(&next_lock);
            }
            return call(kind, error, ^id { return ((pipeline_call)old)(self, name, descriptor, options, error); });
        };
    });
}

static bool replace_compiler(void)
{
    id<MTLDevice> metal = MTLCreateSystemDefaultDevice();
    id<MTL4Compiler> compiler = [metal newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:nil];
    SEL name = @selector(newLibraryWithDescriptor:error:);
    Class class = object_getClass(compiler);

    if (!compiler)
    {
        printf("vkretry: no Metal 4 compiler\n");
        return false;
    }
    replace(class, name, ^id(IMP old) {
        return ^id __attribute__((ns_returns_retained))(id self, id descriptor, NSError *__autoreleasing *error) {
            return call(LIBRARY, error, ^id { return ((library_call)old)(self, name, descriptor, error); });
        };
    });
    replace_pipeline(class, @selector(newComputePipelineStateWithDescriptor:compilerTaskOptions:error:), COMPUTE);
    replace_pipeline(class, @selector(newRenderPipelineStateWithDescriptor:compilerTaskOptions:error:), RENDER);
    return true;
}

static bool create_device(const char *path)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                           .pApplicationInfo = &app };
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkPhysicalDeviceVulkan13Features features = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                  .dynamicRendering = VK_TRUE,
                                                  .maintenance4 = VK_TRUE }; /* LocalSizeId */
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .pNext = &features,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info };
    void *library = dlopen(path, RTLD_NOW);
    PFN_vkGetInstanceProcAddr get;
    PFN_vkCreateInstance create;
    VkPhysicalDevice physical;
    VkInstance instance;
    uint32_t count = 1;
    VkResult result;

    if (!library)
    {
        printf("vkretry: %s\n", dlerror());
        return false;
    }
    get = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
    create = (PFN_vkCreateInstance)get(NULL, "vkCreateInstance");
    if (!ok(create(&instance_info, NULL, &instance), "vkCreateInstance")) return false;
#define LOAD(name) name = (PFN_##name)get(instance, #name);
    FUNCS(LOAD)
#undef LOAD
    result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !count)
    {
        printf("vkretry: no Vulkan device, result %d\n", (int)result);
        return false;
    }
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    if (!ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice")) return false;
    vkGetDeviceQueue(device, 0, 0, &queue);
    return true;
}

static bool create_module(const uint32_t *code, size_t size, VkShaderModule *module)
{
    VkShaderModuleCreateInfo info = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = size,
                                      .pCode = code };

    return ok(vkCreateShaderModule(device, &info, NULL, module), "vkCreateShaderModule");
}

static bool create_objects(void)
{
    VkDescriptorSetLayoutBinding binding = { .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                             .descriptorCount = 1,
                                             .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT };
    VkDescriptorSetLayoutCreateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                 .bindingCount = 1,
                                                 .pBindings = &binding };
    VkDescriptorPoolSize pool_size = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, THREADS + 1 };
    VkDescriptorPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                             .maxSets = THREADS + 1,
                                             .poolSizeCount = 1,
                                             .pPoolSizes = &pool_size };
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set_layout };

    return ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout), "vkCreateDescriptorSetLayout") &&
           ok(vkCreateDescriptorPool(device, &pool_info, NULL, &descriptor_pool), "vkCreateDescriptorPool") &&
           ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "vkCreatePipelineLayout") &&
           create_module(vkretry_comp, sizeof(vkretry_comp), &compute_module) &&
           create_module(vkslowfs_vert, sizeof(vkslowfs_vert), &vertex_module) &&
           create_module(vkretry_frag, sizeof(vkretry_frag), &fragment_module);
}

static VkPipeline create_compute(uint32_t value)
{
    uint32_t values[] = { value, workgroup_size };
    VkSpecializationMapEntry entries[] = { { 0, 0, 4 }, { 1, 4, 4 } };
    VkSpecializationInfo special = { 2, entries, sizeof(values), values };
    VkComputePipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .module = compute_module,
                   .pName = "main",
                   .pSpecializationInfo = &special },
        .layout = layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;

    vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline);
    return pipeline;
}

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
    VkPipelineRenderingCreateInfo rendering = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                                .colorAttachmentCount = 1,
                                                .pColorAttachmentFormats = &color_format };
    VkPipelineVertexInputStateCreateInfo input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO
    };
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    };
    VkViewport area = { .width = SIZE, .height = SIZE, .maxDepth = 1 };
    VkRect2D scissor = { .extent = { SIZE, SIZE } };
    VkPipelineViewportStateCreateInfo viewport = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                   .viewportCount = 1,
                                                   .pViewports = &area,
                                                   .scissorCount = 1,
                                                   .pScissors = &scissor };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1
    };
    VkPipelineMultisampleStateCreateInfo samples = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT
    };
    VkPipelineColorBlendAttachmentState attachment = { .colorWriteMask = 0xf };
    VkPipelineColorBlendStateCreateInfo blend = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                  .attachmentCount = 1,
                                                  .pAttachments = &attachment };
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
                                          .layout = layout };
    VkPipeline pipeline = VK_NULL_HANDLE;

    vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline);
    return pipeline;
}

static bool allocate(const VkMemoryRequirements *req, VkMemoryPropertyFlags flags, VkDeviceMemory *memory)
{
    VkMemoryAllocateInfo info = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req->size };

    while (info.memoryTypeIndex < memory_properties.memoryTypeCount &&
           (!(req->memoryTypeBits & (1u << info.memoryTypeIndex)) ||
            (memory_properties.memoryTypes[info.memoryTypeIndex].propertyFlags & flags) != flags))
        info.memoryTypeIndex++;
    return ok(vkAllocateMemory(device, &info, NULL, memory), "vkAllocateMemory");
}

/* What a thread runs its pipelines with. word is in the buffer that the
 * compute shader adds its value to and that a render target is copied to. */
struct runner
{
    VkCommandBuffer cmd;
    VkFence fence;
    VkDescriptorSet set;
    VkBuffer buffer;
    volatile uint32_t *word;
};

static bool create_runner(struct runner *runner)
{
    VkCommandPoolCreateInfo pool_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                          .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandBufferAllocateInfo cmd_info = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                             .commandBufferCount = 1 };
    VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkDescriptorSetAllocateInfo set_info = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                             .descriptorPool = descriptor_pool,
                                             .descriptorSetCount = 1,
                                             .pSetLayouts = &set_layout };
    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .size = 256,
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    VkDescriptorBufferInfo range = { .range = VK_WHOLE_SIZE };
    VkWriteDescriptorSet write = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                   .descriptorCount = 1,
                                   .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                   .pBufferInfo = &range };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateCommandPool(device, &pool_info, NULL, &cmd_info.commandPool), "vkCreateCommandPool") ||
        !ok(vkAllocateCommandBuffers(device, &cmd_info, &runner->cmd), "vkAllocateCommandBuffers") ||
        !ok(vkCreateFence(device, &fence_info, NULL, &runner->fence), "vkCreateFence") ||
        !ok(vkAllocateDescriptorSets(device, &set_info, &runner->set), "vkAllocateDescriptorSets") ||
        !ok(vkCreateBuffer(device, &buffer_info, NULL, &runner->buffer), "vkCreateBuffer"))
        return false;
    vkGetBufferMemoryRequirements(device, runner->buffer, &req);
    if (!allocate(&req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &memory) ||
        !ok(vkBindBufferMemory(device, runner->buffer, memory, 0), "vkBindBufferMemory") ||
        !ok(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&runner->word), "vkMapMemory"))
        return false;
    range.buffer = runner->buffer;
    write.dstSet = runner->set;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
    return true;
}

/* A render target of color_format */
static bool create_target(VkImage *image, VkImageView *view)
{
    VkImageCreateInfo image_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                     .imageType = VK_IMAGE_TYPE_2D,
                                     .format = color_format,
                                     .extent = { SIZE, SIZE, 1 },
                                     .mipLevels = 1,
                                     .arrayLayers = 1,
                                     .samples = VK_SAMPLE_COUNT_1_BIT,
                                     .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                              VK_IMAGE_USAGE_TRANSFER_SRC_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = color_format,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VkMemoryRequirements req;
    VkDeviceMemory memory;

    if (!ok(vkCreateImage(device, &image_info, NULL, image), "vkCreateImage")) return false;
    vkGetImageMemoryRequirements(device, *image, &req);
    if (!allocate(&req, 0, &memory) || !ok(vkBindImageMemory(device, *image, memory, 0), "vkBindImageMemory"))
        return false;
    view_info.image = *image;
    return ok(vkCreateImageView(device, &view_info, NULL, view), "vkCreateImageView");
}

static void record_dispatch(const struct runner *runner, VkPipeline pipeline)
{
    vkCmdBindPipeline(runner->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(runner->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &runner->set, 0, NULL);
    vkCmdDispatch(runner->cmd, 1, 1, 1);
}

/* A draw, and the copy of a pixel of its target, which the draw makes other
 * than 0 */
static void record_draw(const struct runner *runner, VkPipeline pipeline, VkImage image, VkImageView view)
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
    VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                 .imageOffset = { SIZE / 2, SIZE / 2, 0 },
                                 .imageExtent = { 1, 1, 1 } };

    vkCmdPipelineBarrier(runner->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &barrier);
    vkCmdBeginRendering(runner->cmd, &rendering);
    vkCmdBindPipeline(runner->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(runner->cmd, 3, 1, 0, 0);
    vkCmdEndRendering(runner->cmd);
    barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(runner->cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &barrier);
    vkCmdCopyImageToBuffer(runner->cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, runner->buffer, 1, &region);
}

/* Creates the pipeline of value, runs it once and destroys it: KosmicKrisp
 * gives a pipeline that is like a living one the compiled shaders of that one.
 * Returns whether the pipeline ran. Ends the program when it cannot tell. */
static bool create_and_run(struct runner *runner, enum kind kind, uint32_t value)
{
    VkPipeline pipeline = kind == RENDER ? create_render(value) : create_compute(value);
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkMemoryBarrier to_host = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                                .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &runner->cmd };
    VkImageView view = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    bool submitted;

    if (!pipeline) return false;
    *runner->word = 0;
    if ((kind == RENDER && !create_target(&image, &view)) ||
        !ok(vkResetFences(device, 1, &runner->fence), "vkResetFences") ||
        !ok(vkResetCommandBuffer(runner->cmd, 0), "vkResetCommandBuffer") ||
        !ok(vkBeginCommandBuffer(runner->cmd, &begin), "vkBeginCommandBuffer"))
        _exit(2);
    if (kind == RENDER)
        record_draw(runner, pipeline, image, view);
    else
        record_dispatch(runner, pipeline);
    vkCmdPipelineBarrier(runner->cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, NULL, 0, NULL);
    if (!ok(vkEndCommandBuffer(runner->cmd), "vkEndCommandBuffer")) _exit(2);
    pthread_mutex_lock(&queue_lock);
    submitted = ok(vkQueueSubmit(queue, 1, &submit, runner->fence), "vkQueueSubmit");
    pthread_mutex_unlock(&queue_lock);
    if (!submitted ||
        !ok(vkWaitForFences(device, 1, &runner->fence, VK_TRUE, FENCE_TIMEOUT_NS), "vkWaitForFences"))
        _exit(2);
    vkDestroyPipeline(device, pipeline, NULL);
    return *runner->word != 0;
}

/* Waits until no call has been made for 100 ms: KosmicKrisp compiles a shader
 * of its own after vkCreateDevice has returned, which no case may count. */
static void wait_for_quiet(void)
{
    int calls = -1, before, quiet = 0;

    while (quiet < 10)
    {
        before = calls;
        pthread_mutex_lock(&next_lock);
        calls = next.calls[LIBRARY] + next.calls[COMPUTE] + next.calls[RENDER];
        pthread_mutex_unlock(&next_lock);
        quiet = calls == before && !atomic_load(&running) ? quiet + 1 : 0;
        usleep(10000);
    }
}

static void interrupt(enum kind kind, int calls)
{
    pthread_mutex_lock(&next_lock);
    next.interrupt[kind] = calls;
    pthread_mutex_unlock(&next_lock);
}

static void refuse(bool on)
{
    pthread_mutex_lock(&next_lock);
    next.refuse = on;
    pthread_mutex_unlock(&next_lock);
}

/* Runs a pipeline and compares whether that worked and the calls it took. */
static bool expect(struct runner *runner, const char *name, enum kind pipeline, uint32_t value, bool runs,
                   enum kind kind, int calls)
{
    bool ran, indirect, right;
    int made;

    pthread_mutex_lock(&next_lock);
    memset(next.calls, 0, sizeof(next.calls));
    pthread_mutex_unlock(&next_lock);
    ran = create_and_run(runner, pipeline, value);
    pthread_mutex_lock(&next_lock);
    made = next.calls[kind];
    indirect = kind != RENDER || next.indirect;
    pthread_mutex_unlock(&next_lock);
    right = ran == runs && made == calls && (!runs || indirect);
    printf("vkretry: %s: the pipeline %s%s after %d calls: %s\n", name, ran ? "runs" : "does not run",
           ran && !indirect ? " without indirect command buffers" : "", made, right ? "ok" : "wrong");
    return right;
}

struct creator
{
    struct runner runner;
    pthread_t thread;
    bool ran; /* all pipelines */
};

static void *create_all_the_time(void *arg)
{
    struct creator *creator = arg;

    while (!atomic_load(&stop))
        @autoreleasepool
        {
            creator->ran &= create_and_run(&creator->runner, COMPUTE, atomic_fetch_add(&next_value, 1));
        }
    return NULL;
}

/* Any thread's compile can be the one that is interrupted. Each thread waits
 * for its own, so all interruptions have had their retry at the end. */
static bool expect_alone(struct runner *runner)
{
    struct creator creators[THREADS];
    bool ran = true, right;

    for (int i = 0; i < THREADS; i++)
    {
        creators[i].ran = true;
        if (!create_runner(&creators[i].runner)) _exit(2);
    }
    for (int i = 0; i < THREADS; i++)
        pthread_create(&creators[i].thread, NULL, create_all_the_time, &creators[i]);
    usleep(50000);
    atomic_store(&watch, true);
    for (int i = 0; i < ROUNDS; i++)
    {
        interrupt(COMPUTE, 1);
        ran &= create_and_run(runner, COMPUTE, atomic_fetch_add(&next_value, 1));
    }
    atomic_store(&stop, true);
    for (int i = 0; i < THREADS; i++)
    {
        pthread_join(creators[i].thread, NULL);
        ran &= creators[i].ran;
    }
    atomic_store(&watch, false);
    right = ran && atomic_load(&retries) == ROUNDS && !atomic_load(&beside);
    printf("vkretry: alone: %s pipelines run, %d retries for %d interruptions, %d calls beside a retry: %s\n",
           ran ? "all" : "not all", atomic_load(&retries), ROUNDS, atomic_load(&beside), right ? "ok" : "wrong");
    return right;
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
        struct runner runner;
        bool right = true;
        uint32_t value;

        if (argc != 2)
        {
            printf("usage: vkretry <libvulkan.1.dylib>\n");
            return 2;
        }
        setvbuf(stdout, NULL, _IONBF, 0);
        signal(SIGALRM, watchdog);
        alarm(WATCHDOG_SECONDS);
        if (!replace_compiler() || !create_device(argv[1]) || !create_objects() || !create_runner(&runner))
            _exit(2);
        wait_for_quiet();

        interrupt(LIBRARY, 1);
        right &= expect(&runner, "library", COMPUTE, atomic_fetch_add(&next_value, 1), true, LIBRARY, 2);
        interrupt(COMPUTE, 1);
        right &= expect(&runner, "compute", COMPUTE, atomic_fetch_add(&next_value, 1), true, COMPUTE, 2);
        interrupt(RENDER, 1);
        right &= expect(&runner, "render", RENDER, atomic_fetch_add(&next_value, 1), true, RENDER, 2);

        value = atomic_fetch_add(&next_value, 1);
        interrupt(COMPUTE, 1000);
        right &= expect(&runner, "crasher", COMPUTE, value, false, COMPUTE, 2);
        right &= expect(&runner, "crasher again", COMPUTE, value, false, COMPUTE, 1);
        interrupt(COMPUTE, 1);
        workgroup_size = 2;
        right &= expect(&runner, "crasher, other size", COMPUTE, value, true, COMPUTE, 2);
        workgroup_size = 1;

        /* Two calls with indirect command buffers and two without */
        interrupt(RENDER, 1000);
        right &= expect(&runner, "render crasher", RENDER, value, false, RENDER, 4);
        interrupt(RENDER, 1);
        color_format = VK_FORMAT_R16G16B16A16_SFLOAT;
        right &= expect(&runner, "render crasher, other format", RENDER, value, true, RENDER, 2);

        refuse(true);
        right &= expect(&runner, "refused", COMPUTE, atomic_fetch_add(&next_value, 1), false, COMPUTE, 1);
        value = atomic_fetch_add(&next_value, 1);
        interrupt(COMPUTE, 1);
        right &= expect(&runner, "refused after an interruption", COMPUTE, value, false, COMPUTE, 2);
        refuse(false);
        interrupt(COMPUTE, 1);
        right &= expect(&runner, "interrupted again", COMPUTE, value, true, COMPUTE, 2);

        right &= expect_alone(&runner);
        _exit(right ? 0 : 1);
    }
}
