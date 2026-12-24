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
 * interruption. No shader here crashes the service. Cases:
 *
 *   library, compute, render   the first call is interrupted: the pipeline is
 *                              created, with one more call. A render pipeline
 *                              still supports indirect command buffers, which
 *                              KosmicKrisp does without after other errors.
 *   crasher                    every call is interrupted: no pipeline after
 *                              two calls, and after one when the same pipeline
 *                              is created again. The same shader with another
 *                              workgroup size or color format, interrupted
 *                              once, is created after two.
 *   refused                    another error: no second call. After an
 *                              interruption one, and one more when the same
 *                              pipeline is interrupted again.
 *   alone                      three threads create pipelines all the time,
 *                              and no call of theirs runs during a retry.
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

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkCreateDevice)                                                                              \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateGraphicsPipelines)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

enum kind { LIBRARY, COMPUTE, RENDER, KINDS };

/* What the next calls of a thread get, and how many it made. */
static _Thread_local struct
{
    int interrupt[KINDS]; /* calls to interrupt */
    bool refuse;          /* fail pipelines with another error */
    int calls[KINDS];
    bool watch;           /* the call after an interruption has to be alone */
    bool retrying;
    bool indirect;        /* the last render pipeline was for indirect command buffers */
} mine;

static atomic_int running, beside;
static atomic_bool retry_runs, stop;
static atomic_uint next_value = 1;

static VkDevice device;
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
    bool retry = mine.retrying;
    id result;

    mine.calls[kind]++;
    mine.retrying = false;
    if (mine.interrupt[kind])
    {
        mine.interrupt[kind]--;
        mine.retrying = mine.watch;
        return failure(error, @"Compilation failed due to an interrupted connection: "
                              @"XPC_ERROR_CONNECTION_INTERRUPTED. This error occurred after "
                              @"multiple retries.");
    }
    if (mine.refuse && kind != LIBRARY) return failure(error, @"This pipeline is not supported.");

    if (atomic_fetch_add(&running, 1) && retry) atomic_fetch_add(&beside, 1);
    if (atomic_load(&retry_runs)) atomic_fetch_add(&beside, 1);
    if (retry)
    {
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
                mine.indirect = ((MTL4RenderPipelineDescriptor *)descriptor).supportIndirectCommandBuffers ==
                                MTL4IndirectCommandBufferSupportStateEnabled;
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
    return ok(vkCreateDevice(physical, &device_info, NULL, &device), "vkCreateDevice");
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
    VkDescriptorSetLayout set;
    VkPipelineLayoutCreateInfo layout_info = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                               .setLayoutCount = 1,
                                               .pSetLayouts = &set };

    return ok(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set), "vkCreateDescriptorSetLayout") &&
           ok(vkCreatePipelineLayout(device, &layout_info, NULL, &layout), "vkCreatePipelineLayout") &&
           create_module(vkretry_comp, sizeof(vkretry_comp), &compute_module) &&
           create_module(vkslowfs_vert, sizeof(vkslowfs_vert), &vertex_module) &&
           create_module(vkretry_frag, sizeof(vkretry_frag), &fragment_module);
}

static bool create_compute(uint32_t value)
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

    return vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline) == VK_SUCCESS && pipeline;
}

static bool create_render(uint32_t value)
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
    VkViewport area = { .width = 16, .height = 16, .maxDepth = 1 };
    VkRect2D scissor = { .extent = { 16, 16 } };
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

    return vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline) == VK_SUCCESS && pipeline;
}

/* Creates a pipeline and compares whether that worked and the calls it took. */
static bool expect(const char *name, bool (*create)(uint32_t), uint32_t value, bool created, enum kind kind,
                   int calls)
{
    bool got, right;

    memset(mine.calls, 0, sizeof(mine.calls));
    got = create(value);
    right = got == created && mine.calls[kind] == calls && (!created || kind != RENDER || mine.indirect);
    printf("vkretry: %s: %s%s after %d calls: %s\n", name, got ? "a pipeline" : "no pipeline",
           got && kind == RENDER && !mine.indirect ? " without indirect command buffers" : "",
           mine.calls[kind], right ? "ok" : "wrong");
    return right;
}

static void *create_all_the_time(void *arg)
{
    while (!atomic_load(&stop))
        @autoreleasepool { create_compute(atomic_fetch_add(&next_value, 1)); }
    return arg;
}

static bool expect_alone(void)
{
    pthread_t threads[THREADS];
    int created = 0;

    for (int i = 0; i < THREADS; i++) pthread_create(&threads[i], NULL, create_all_the_time, NULL);
    usleep(50000);
    mine.watch = true;
    for (int i = 0; i < ROUNDS; i++)
    {
        mine.interrupt[COMPUTE] = 1;
        mine.retrying = false;
        created += create_compute(atomic_fetch_add(&next_value, 1));
    }
    mine.watch = false;
    atomic_store(&stop, true);
    for (int i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    printf("vkretry: alone: %d of %d pipelines, %d calls beside a retry: %s\n", created, ROUNDS,
           atomic_load(&beside), created == ROUNDS && !atomic_load(&beside) ? "ok" : "wrong");
    return created == ROUNDS && !atomic_load(&beside);
}

int main(int argc, char **argv)
{
    @autoreleasepool
    {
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
        if (!create_device(argv[1]) || !create_objects() || !replace_compiler()) _exit(2);

        mine.interrupt[LIBRARY] = 1;
        right &= expect("library", create_compute, atomic_fetch_add(&next_value, 1), true, LIBRARY, 2);
        mine.interrupt[COMPUTE] = 1;
        right &= expect("compute", create_compute, atomic_fetch_add(&next_value, 1), true, COMPUTE, 2);
        mine.interrupt[RENDER] = 1;
        right &= expect("render", create_render, atomic_fetch_add(&next_value, 1), true, RENDER, 2);

        value = atomic_fetch_add(&next_value, 1);
        mine.interrupt[COMPUTE] = 1000;
        right &= expect("crasher", create_compute, value, false, COMPUTE, 2);
        right &= expect("crasher again", create_compute, value, false, COMPUTE, 1);
        mine.interrupt[COMPUTE] = 1;
        workgroup_size = 2;
        right &= expect("crasher, other size", create_compute, value, true, COMPUTE, 2);
        workgroup_size = 1;

        /* Two calls with indirect command buffers and two without */
        mine.interrupt[RENDER] = 1000;
        right &= expect("render crasher", create_render, value, false, RENDER, 4);
        mine.interrupt[RENDER] = 1;
        color_format = VK_FORMAT_R16G16B16A16_SFLOAT;
        right &= expect("render crasher, other format", create_render, value, true, RENDER, 2);

        mine.refuse = true;
        right &= expect("refused", create_compute, atomic_fetch_add(&next_value, 1), false, COMPUTE, 1);
        value = atomic_fetch_add(&next_value, 1);
        mine.interrupt[COMPUTE] = 1;
        right &= expect("refused after an interruption", create_compute, value, false, COMPUTE, 2);
        mine.refuse = false;
        mine.interrupt[COMPUTE] = 1;
        right &= expect("interrupted again", create_compute, value, true, COMPUTE, 2);

        right &= expect_alone();
        _exit(right ? 0 : 1);
    }
}
