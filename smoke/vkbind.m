/*
 * vkbind <libvulkan.1.dylib> error|destroy: check that KosmicKrisp tracks the
 * Metal command buffer it commits for a sparse bind, as it does those of a
 * program (mach9 #525). Each case binds one page of a sparse buffer, and runs
 * in a process of its own:
 *
 *   error    the bind's command buffer fails. The device has to be lost within
 *            2 s.
 *   destroy  Metal reports the completion of the bind's command buffer 1 s
 *            late. The program waits for the queue and destroys its objects,
 *            and vkDestroyDevice must not return before the report: until
 *            then the driver has to take the command buffer for running.
 *
 * Both are done to the feedback handlers of Metal's commit options, whose
 * method this program replaces in its own process, so the driver has nothing
 * for the test and the GPU does nothing but the bind.
 *
 * Exits with 0 when the case passes, 1 when it fails, and 2 when it cannot run
 * or its watchdog ends it. Build it without ARC against the Vulkan headers (-I)
 * the loader was built with.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <objc/runtime.h>

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
    X(vkGetPhysicalDeviceProperties)                                                               \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                    \
    X(vkCreateDevice)                                                                              \
    X(vkDestroyDevice)                                                                             \
    X(vkGetDeviceQueue)                                                                            \
    X(vkCreateBuffer)                                                                              \
    X(vkDestroyBuffer)                                                                             \
    X(vkGetBufferMemoryRequirements)                                                               \
    X(vkAllocateMemory)                                                                            \
    X(vkFreeMemory)                                                                                \
    X(vkQueueBindSparse)                                                                           \
    X(vkQueueWaitIdle)

#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#undef DECLARE

#define LOST_SECONDS 2.0
#define LATE_SECONDS 1
#define WATCHDOG_SECONDS 8

enum fault
{
    FAULT_NONE,
    FAULT_ERROR,
    FAULT_LATE,
};

/* What happens to the feedback handlers added from now on, how many it
 * happened to, and whether a late one was called. */
static atomic_int fault;
static atomic_int faults;
static atomic_bool reported;

@interface FailedFeedback : NSObject <MTL4CommitFeedback>
@end

@implementation FailedFeedback
- (NSError *)error
{
    return [NSError errorWithDomain:MTL4CommandQueueErrorDomain
                               code:MTL4CommandQueueErrorTimeout
                           userInfo:@{NSLocalizedDescriptionKey : @"put in by vkbind"}];
}
- (CFTimeInterval)GPUStartTime
{
    return 0;
}
- (CFTimeInterval)GPUEndTime
{
    return 0;
}
@end

static void need(bool good, const char *what)
{
    if (good) return;
    printf("vkbind: %s failed\n", what);
    exit(2);
}

static void watchdog(int sig)
{
    static const char message[] = "vkbind: no result within the watchdog's limit\n";

    (void)sig;
    (void)write(STDOUT_FILENO, message, sizeof(message) - 1);
    _exit(2);
}

static double now(void)
{
    return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
}

static void replace_feedback_handlers(void)
{
    SEL name = @selector(addFeedbackHandler:);
    MTL4CommitOptions *options = [MTL4CommitOptions new];
    Method method = class_getInstanceMethod(object_getClass(options), name);
    void (*original)(id, SEL, MTL4CommitFeedbackHandler);

    [options release];
    need(method != NULL, "finding Metal's addFeedbackHandler:");
    original = (void (*)(id, SEL, MTL4CommitFeedbackHandler))method_getImplementation(method);
    method_setImplementation(
        method, imp_implementationWithBlock(^(id self, MTL4CommitFeedbackHandler handler) {
            switch (atomic_load(&fault))
            {
            case FAULT_ERROR:
                atomic_fetch_add(&faults, 1);
                original(self, name, ^(id<MTL4CommitFeedback> feedback) {
                    (void)feedback;
                    handler([[FailedFeedback new] autorelease]);
                });
                break;
            case FAULT_LATE:
                atomic_fetch_add(&faults, 1);
                original(self, name, ^(id<MTL4CommitFeedback> feedback) {
                    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, LATE_SECONDS * NSEC_PER_SEC),
                                   dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{
                                       atomic_store(&reported, true);
                                       handler(feedback);
                                   });
                });
                break;
            default:
                original(self, name, handler);
                break;
            }
        }));
}

int main(int argc, char **argv)
{
    static const float priority = 1.0f;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    PFN_vkCreateInstance vkCreateInstance;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkPhysicalDeviceProperties props;
    VkQueueFamilyProperties families[16];
    VkMemoryRequirements req;
    VkDevice device;
    VkQueue queue;
    VkBuffer buffer;
    VkDeviceMemory memory;
    VkResult result;
    uint32_t count, family;
    double start;
    void *loader;
    bool error, good;

    setvbuf(stdout, NULL, _IOLBF, 0);
    error = argc == 3 && !strcmp(argv[2], "error");
    if (argc != 3 || (!error && strcmp(argv[2], "destroy")))
    {
        printf("usage: vkbind <libvulkan.1.dylib> error|destroy\n");
        return 2;
    }
    signal(SIGALRM, watchdog);
    alarm(WATCHDOG_SECONDS);
    replace_feedback_handlers();

    loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!loader)
    {
        printf("vkbind: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    vkGetInstanceProcAddr =
        (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
    need(vkGetInstanceProcAddr != NULL, "finding vkGetInstanceProcAddr");
    vkCreateInstance = (PFN_vkCreateInstance)vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    need(vkCreateInstance != NULL, "finding vkCreateInstance");

    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vkbind",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo instance_info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                           .pApplicationInfo = &app };
    need(vkCreateInstance(&instance_info, NULL, &instance) == VK_SUCCESS, "vkCreateInstance");
#define LOAD(name)                                                                                 \
    name = (PFN_##name)vkGetInstanceProcAddr(instance, #name);                                     \
    need(name != NULL, "finding " #name);
    FUNCS(LOAD)
#undef LOAD

    count = 1;
    result = vkEnumeratePhysicalDevices(instance, &count, &physical);
    need((result == VK_SUCCESS || result == VK_INCOMPLETE) && count, "vkEnumeratePhysicalDevices");
    vkGetPhysicalDeviceProperties(physical, &props);
    printf("vkbind: device %s, driverVersion %#x\n", props.deviceName, props.driverVersion);
    count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    for (family = 0; family < count; family++)
        if (families[family].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT) break;
    need(family < count, "finding a queue family with sparse binding");

    VkPhysicalDeviceFeatures features = { .sparseBinding = VK_TRUE,
                                          .sparseResidencyBuffer = VK_TRUE };
    VkDeviceQueueCreateInfo queue_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                           .queueFamilyIndex = family,
                                           .queueCount = 1,
                                           .pQueuePriorities = &priority };
    VkDeviceCreateInfo device_info = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                       .queueCreateInfoCount = 1,
                                       .pQueueCreateInfos = &queue_info,
                                       .pEnabledFeatures = &features };
    need(vkCreateDevice(physical, &device_info, NULL, &device) == VK_SUCCESS, "vkCreateDevice");
    vkGetDeviceQueue(device, family, 0, &queue);

    VkBufferCreateInfo buffer_info = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                       .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT |
                                                VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT,
                                       .size = 1 << 20,
                                       .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    need(vkCreateBuffer(device, &buffer_info, NULL, &buffer) == VK_SUCCESS, "vkCreateBuffer");
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkMemoryAllocateInfo alloc = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                   .allocationSize = req.alignment,
                                   .memoryTypeIndex = (uint32_t)__builtin_ctz(req.memoryTypeBits) };
    need(vkAllocateMemory(device, &alloc, NULL, &memory) == VK_SUCCESS, "vkAllocateMemory");

    VkSparseMemoryBind bind = { .size = req.alignment, .memory = memory };
    VkSparseBufferMemoryBindInfo buffer_bind = { .buffer = buffer,
                                                 .bindCount = 1,
                                                 .pBinds = &bind };
    VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                              .bufferBindCount = 1,
                              .pBufferBinds = &buffer_bind };
    start = now();
    atomic_store(&fault, error ? FAULT_ERROR : FAULT_LATE);
    result = vkQueueBindSparse(queue, 1, &info, VK_NULL_HANDLE);
    atomic_store(&fault, FAULT_NONE);
    need(result == VK_SUCCESS, "vkQueueBindSparse");
    need(atomic_load(&faults) > 0, "changing the feedback of the bind's command buffer");

    do
    {
        result = vkQueueWaitIdle(queue);
        if (!error || result != VK_SUCCESS) break;
        usleep(10000);
    } while (now() - start < LOST_SECONDS);
    need(result == VK_SUCCESS || (error && result == VK_ERROR_DEVICE_LOST), "vkQueueWaitIdle");

    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
    vkDestroyDevice(device, NULL);
    good = error ? result == VK_ERROR_DEVICE_LOST : atomic_load(&reported);
    if (error)
        printf("vkbind: error: the device was %s after the bind's command buffer failed\n",
               good ? "lost" : "not lost");
    else
        printf("vkbind: destroy: vkDestroyDevice returned %s the bind's command buffer was reported "
               "complete, %.1f s after the bind\n",
               good ? "after" : "before", now() - start);
    return good ? 0 : 1;
}
