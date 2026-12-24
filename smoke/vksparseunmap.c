/*
 * vksparseunmap <libvulkan.1.dylib> [<rounds>]: check that a shader
 * neither reads nor writes the memory of sparse tiles that were unmapped
 * before it, when nothing is mapped after them.
 *
 * Metal can apply the unmaps at the end of a series of mapping updates too
 * late for a command buffer that waits for them (#511). KosmicKrisp maps a
 * page of a spare buffer after them (KK_WORKAROUND_24). Without that, on an M5
 * Max with macOS 27.3.1, 26 to 43 of 300 rounds were wrong for the buffer in
 * every run without other GPU work, and up to 40 % beside it. The image needs
 * that work to fail often: 5 of 10000 rounds without it, 2 to 55 of 300 beside
 * it. So alone on the Mac only the buffer shows that the page is not mapped.
 *
 * A buffer, then a storage image, has 64 tiles. Each round maps all of them to
 * their own pages, unmaps two rows of 7 with the next vkQueueBindSparse, and
 * dispatches a shader that waits for that with a semaphore. The shader reads
 * from each tile a value and the number of the last round that wrote the page,
 * then writes the number of this round. A tile without memory has to read 0,
 * and the next round, which has it mapped again, must not find the number of a
 * round in which it had none. KosmicKrisp drops stores to buffer tiles without
 * memory by itself, so only the image can fail that. The rounds are submitted
 * without waiting for the GPU.
 *
 * Prints a line for the buffer and one for the image and exits with 1 when a
 * value is wrong, else 2 when something failed, 0 otherwise. alarm() ends a
 * run that hangs. Build it against the Vulkan headers (-I) the loader was
 * built with.
 */
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vksparseunmap.comp.h"

#define TILES 64u
#define PAGE 65536u
#define UNMAPPED 7u
/* Rounds on the GPU at a time, and the command buffers of a device. */
#define IN_FLIGHT 16u
#define WATCHDOG_SECONDS 10

enum { MODE_BUFFER = 0, MODE_IMAGE = 1, MODE_INIT = 2 };

#define FUNCS(X)                                                                                   \
    X(vkEnumeratePhysicalDevices)                                                                  \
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
    X(vkCreateSemaphore)                                                                           \
    X(vkWaitSemaphores)                                                                            \
    X(vkCreateDescriptorSetLayout)                                                                 \
    X(vkCreateDescriptorPool)                                                                      \
    X(vkAllocateDescriptorSets)                                                                    \
    X(vkUpdateDescriptorSets)                                                                      \
    X(vkCreatePipelineLayout)                                                                      \
    X(vkCreateShaderModule)                                                                        \
    X(vkCreateComputePipelines)                                                                    \
    X(vkCreateCommandPool)                                                                         \
    X(vkAllocateCommandBuffers)                                                                    \
    X(vkBeginCommandBuffer)                                                                        \
    X(vkEndCommandBuffer)                                                                          \
    X(vkQueueSubmit)                                                                               \
    X(vkCmdPipelineBarrier)                                                                        \
    X(vkCmdBindPipeline)                                                                           \
    X(vkCmdBindDescriptorSets)                                                                     \
    X(vkCmdPushConstants)                                                                          \
    X(vkCmdDispatch)
#define DECLARE(name) static PFN_##name name;
FUNCS(DECLARE)
#define CHECK(call)                                                                                \
    do {                                                                                           \
        VkResult result_ = (call);                                                                 \
        if (result_ != VK_SUCCESS) {                                                               \
            printf("vksparseunmap: %s: %d\n", #call, result_);                                     \
            exit(2);                                                                               \
        }                                                                                          \
    } while (0)

/* A device with one sparse resource of each kind, both on one memory. */
struct gpu {
    VkDevice device;
    VkQueue queue;
    VkCommandBuffer commands[IN_FLIGHT];
    VkPipelineLayout layout;
    VkPipeline pipeline;
    VkDescriptorSet set;
    VkSemaphore semaphore; /* a timeline */
    uint64_t submitted;    /* its last value */
    VkBuffer buffer;
    VkImage image;
    VkDeviceMemory memory;
    uint32_t (*results)[2];
};

static VkPhysicalDevice physical_device;
static VkPhysicalDeviceMemoryProperties memory_properties;

static VkDeviceMemory allocate(VkDevice device, const VkMemoryRequirements *req,
                               VkMemoryPropertyFlags flags)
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
    printf("vksparseunmap: no memory type\n");
    exit(2);
}

static void create_resources(struct gpu *g, VkImageView *view, VkBuffer *results, uint32_t rounds)
{
    VkBufferCreateInfo buffer = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                  .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT |
                                           VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT |
                                           VK_BUFFER_CREATE_SPARSE_ALIASED_BIT,
                                  .size = TILES * PAGE,
                                  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    VkImageCreateInfo image = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .flags = VK_IMAGE_CREATE_SPARSE_BINDING_BIT |
                                         VK_IMAGE_CREATE_SPARSE_RESIDENCY_BIT |
                                         VK_IMAGE_CREATE_SPARSE_ALIASED_BIT,
                                .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R32_UINT,
                                .extent = { 1024, 1024, 1 },
                                .mipLevels = 1,
                                .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT,
                                .usage = VK_IMAGE_USAGE_STORAGE_BIT };
    VkImageViewCreateInfo view_info = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                        .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                        .format = VK_FORMAT_R32_UINT,
                                        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                                              1 } };
    VkMemoryRequirements req, image_req;
    VkDeviceMemory memory;

    CHECK(vkCreateBuffer(g->device, &buffer, NULL, &g->buffer));
    CHECK(vkCreateImage(g->device, &image, NULL, &g->image));
    view_info.image = g->image;
    CHECK(vkCreateImageView(g->device, &view_info, NULL, view));
    vkGetBufferMemoryRequirements(g->device, g->buffer, &req);
    vkGetImageMemoryRequirements(g->device, g->image, &image_req);
    req.memoryTypeBits &= image_req.memoryTypeBits;
    if (image_req.size != req.size || req.size != TILES * PAGE) {
        printf("vksparseunmap: the image or the buffer does not have %u tiles\n", TILES);
        exit(2);
    }
    g->memory = allocate(g->device, &req, 0);

    buffer.flags = 0;
    buffer.size = rounds * TILES * sizeof(*g->results);
    CHECK(vkCreateBuffer(g->device, &buffer, NULL, results));
    vkGetBufferMemoryRequirements(g->device, *results, &req);
    memory = allocate(g->device, &req,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    CHECK(vkBindBufferMemory(g->device, *results, memory, 0));
    CHECK(vkMapMemory(g->device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&g->results));
}

static void create_gpu(struct gpu *g, uint32_t rounds)
{
    const float priority = 1.0f;
    VkPhysicalDeviceVulkan12Features features12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .timelineSemaphore = VK_TRUE
    };
    VkPhysicalDeviceFeatures features = { .sparseBinding = VK_TRUE,
                                          .sparseResidencyBuffer = VK_TRUE,
                                          .sparseResidencyImage2D = VK_TRUE,
                                          .sparseResidencyAliased = VK_TRUE };
    VkDeviceQueueCreateInfo queue = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                      .queueCount = 1,
                                      .pQueuePriorities = &priority };
    VkDeviceCreateInfo device = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                  .pNext = &features12,
                                  .queueCreateInfoCount = 1,
                                  .pQueueCreateInfos = &queue,
                                  .pEnabledFeatures = &features };
    VkSemaphoreTypeCreateInfo timeline = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                           .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
    VkSemaphoreCreateInfo semaphore = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &timeline, 0 };
    const VkDescriptorType types[3] = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
    const VkDescriptorPoolSize sizes[2] = { { types[0], 2 }, { types[1], 1 } };
    VkDescriptorSetLayoutBinding bindings[3];
    VkDescriptorSetLayoutCreateInfo set_layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 3,
        .pBindings = bindings
    };
    VkDescriptorPoolCreateInfo set_pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 2,
        .pPoolSizes = sizes
    };
    VkDescriptorSetAllocateInfo set = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorSetCount = 1 };
    VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 };
    VkPipelineLayoutCreateInfo layout = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .setLayoutCount = 1,
                                          .pushConstantRangeCount = 1,
                                          .pPushConstantRanges = &push };
    VkShaderModuleCreateInfo module = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                        .codeSize = sizeof(vksparseunmap_comp),
                                        .pCode = vksparseunmap_comp };
    VkComputePipelineCreateInfo pipeline = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                   .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                   .pName = "main" }
    };
    VkCommandPoolCreateInfo pool = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandBufferAllocateInfo commands = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = IN_FLIGHT
    };
    VkDescriptorBufferInfo buffers[3] = { { .range = VK_WHOLE_SIZE }, { 0 },
                                          { .range = VK_WHOLE_SIZE } };
    VkDescriptorImageInfo image = { .imageLayout = VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet writes[3];
    VkDescriptorSetLayout set_layout;

    CHECK(vkCreateDevice(physical_device, &device, NULL, &g->device));
    vkGetDeviceQueue(g->device, 0, 0, &g->queue);
    CHECK(vkCreateSemaphore(g->device, &semaphore, NULL, &g->semaphore));
    create_resources(g, &image.imageView, &buffers[2].buffer, rounds);
    buffers[0].buffer = g->buffer;

    for (uint32_t i = 0; i < 3; i++)
        bindings[i] = (VkDescriptorSetLayoutBinding){ i, types[i], 1, VK_SHADER_STAGE_COMPUTE_BIT,
                                                      NULL };
    CHECK(vkCreateDescriptorSetLayout(g->device, &set_layout_info, NULL, &set_layout));
    CHECK(vkCreateDescriptorPool(g->device, &set_pool_info, NULL, &set.descriptorPool));
    set.pSetLayouts = layout.pSetLayouts = &set_layout;
    CHECK(vkAllocateDescriptorSets(g->device, &set, &g->set));
    for (uint32_t i = 0; i < 3; i++)
        writes[i] = (VkWriteDescriptorSet){ .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                            .dstSet = g->set,
                                            .dstBinding = i,
                                            .descriptorCount = 1,
                                            .descriptorType = types[i],
                                            .pImageInfo = &image,
                                            .pBufferInfo = &buffers[i] };
    vkUpdateDescriptorSets(g->device, 3, writes, 0, NULL);
    CHECK(vkCreatePipelineLayout(g->device, &layout, NULL, &g->layout));
    CHECK(vkCreateShaderModule(g->device, &module, NULL, &pipeline.stage.module));
    pipeline.layout = g->layout;
    CHECK(vkCreateComputePipelines(g->device, VK_NULL_HANDLE, 1, &pipeline, NULL, &g->pipeline));
    CHECK(vkCreateCommandPool(g->device, &pool, NULL, &commands.commandPool));
    CHECK(vkAllocateCommandBuffers(g->device, &commands, g->commands));
}

/* The first of the UNMAPPED tiles that a round takes the memory of, one row of
 * 8 tiles for each <which>: 0 or 1. */
static uint32_t first_unmapped(uint32_t round, uint32_t which)
{
    return (round * 3 + which * 4) % 8 * 8 + (round >> which & 1);
}

static bool is_unmapped(uint32_t round, uint32_t tile)
{
    return tile - first_unmapped(round, 0) < UNMAPPED || tile - first_unmapped(round, 1) < UNMAPPED;
}

/* Map all tiles, or with <unmap> take the memory of those of <round>, after
 * the work submitted before. */
static void bind(struct gpu *g, uint32_t mode, uint32_t round, bool unmap)
{
    VkSparseMemoryBind tiles[2];
    VkSparseImageMemoryBind regions[2];
    VkSparseBufferMemoryBindInfo buffer = { g->buffer, unmap ? 2 : 1, tiles };
    VkSparseImageMemoryBindInfo image = { g->image, unmap ? 2 : 1, regions };
    const uint64_t wait = g->submitted, signal = ++g->submitted;
    VkTimelineSemaphoreSubmitInfo values = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &wait,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &signal
    };
    VkBindSparseInfo info = { .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
                              .pNext = &values,
                              .waitSemaphoreCount = 1,
                              .pWaitSemaphores = &g->semaphore,
                              .bufferBindCount = mode != MODE_IMAGE,
                              .pBufferBinds = &buffer,
                              .imageBindCount = mode == MODE_IMAGE,
                              .pImageBinds = &image,
                              .signalSemaphoreCount = 1,
                              .pSignalSemaphores = &g->semaphore };

    for (uint32_t i = 0; i < 2; i++) {
        const uint32_t first = unmap ? first_unmapped(round, i) : 0;

        tiles[i] = (VkSparseMemoryBind){ .resourceOffset = (VkDeviceSize)first * PAGE,
                                         .size = (unmap ? UNMAPPED : TILES) * PAGE,
                                         .memory = unmap ? VK_NULL_HANDLE : g->memory };
        regions[i] = (VkSparseImageMemoryBind){
            .subresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 },
            .offset = { (int32_t)(first % 8 * 128), (int32_t)(first / 8 * 128), 0 },
            .extent = { unmap ? UNMAPPED * 128 : 1024, unmap ? 128 : 1024, 1 },
            .memory = unmap ? VK_NULL_HANDLE : g->memory
        };
    }
    CHECK(vkQueueBindSparse(g->queue, 1, &info, VK_NULL_HANDLE));
}

static void wait_for(struct gpu *g, uint64_t value)
{
    VkSemaphoreWaitInfo info = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                 .semaphoreCount = 1,
                                 .pSemaphores = &g->semaphore,
                                 .pValues = &value };
    CHECK(vkWaitSemaphores(g->device, &info, UINT64_MAX));
}

/* Dispatch the shader with command buffer <index> after the work before. */
static void dispatch(struct gpu *g, uint32_t index, uint32_t mode, uint32_t round)
{
    const uint32_t push[2] = { mode, round };
    const uint64_t wait = g->submitted, signal = ++g->submitted;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    VkImageMemoryBarrier general = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g->image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 }
    };
    VkMemoryBarrier to_host = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT,
                                VK_ACCESS_HOST_READ_BIT };
    VkTimelineSemaphoreSubmitInfo values = {
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .waitSemaphoreValueCount = 1,
        .pWaitSemaphoreValues = &wait,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &signal
    };
    VkCommandBuffer commands = g->commands[index];
    VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                            .pNext = &values,
                            .waitSemaphoreCount = 1,
                            .pWaitSemaphores = &g->semaphore,
                            .pWaitDstStageMask = &stage,
                            .commandBufferCount = 1,
                            .pCommandBuffers = &commands,
                            .signalSemaphoreCount = 1,
                            .pSignalSemaphores = &g->semaphore };

    CHECK(vkBeginCommandBuffer(commands, &begin));
    if (mode == (MODE_IMAGE | MODE_INIT))
        vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1,
                             &general);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, g->pipeline);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, g->layout, 0, 1, &g->set, 0,
                            NULL);
    vkCmdPushConstants(commands, g->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkCmdDispatch(commands, 1, 1, 1);
    vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                         0, 1, &to_host, 0, NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(commands));
    CHECK(vkQueueSubmit(g->queue, 1, &submit, VK_NULL_HANDLE));
}

static bool run(struct gpu *g, uint32_t mode, uint32_t rounds)
{
    uint32_t tags[TILES] = { 0 }, stale = 0, stray = 0, other = 0;

    /* The first round has number 1: 0 is the tag every tile starts with. */
    bind(g, mode, 0, false);
    dispatch(g, 0, mode | MODE_INIT, 0);
    wait_for(g, g->submitted);
    for (uint32_t r = 1; r < rounds; r++) {
        if (g->submitted > 3 * (IN_FLIGHT - 1)) wait_for(g, g->submitted - 3 * (IN_FLIGHT - 1));
        bind(g, mode, r, false);
        bind(g, mode, r, true);
        dispatch(g, r % IN_FLIGHT, mode, r);
    }
    wait_for(g, g->submitted);

    for (uint32_t r = 1; r < rounds; r++) {
        bool is_stale = false, is_stray = false, is_other = false;

        for (uint32_t i = 0; i < TILES; i++) {
            const uint32_t value = g->results[r * TILES + i][0];
            const uint32_t tag = g->results[r * TILES + i][1];

            if (is_unmapped(r, i)) {
                is_stale |= value || tag;
                continue;
            }
            if (tag != tags[i]) {
                /* Only a round in which the tile had no memory can have left it. */
                if (tag > tags[i] && tag < r && is_unmapped(tag, i))
                    is_stray = true;
                else
                    is_other = true;
            }
            is_other |= value != i + 1;
            tags[i] = r;
        }
        stale += is_stale;
        stray += is_stray;
        other += is_other;
    }
    printf("vksparseunmap: %s: %u rounds: %u read the memory of an unmapped tile, %u found a write "
           "to one, %u are wrong otherwise%s\n", mode == MODE_IMAGE ? "image" : "buffer",
           rounds - 1, stale, stray, other, stale || stray || other ? "" : ": ok");
    return !stale && !stray && !other;
}

int main(int argc, char **argv)
{
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                              .pApplicationName = "mach9 vksparseunmap",
                              .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo info = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                  .pApplicationInfo = &app };
    const uint32_t rounds = argc > 2 ? (uint32_t)atoi(argv[2]) + 1 : 301;
    static struct gpu gpu;
    PFN_vkGetInstanceProcAddr get_instance_proc;
    PFN_vkCreateInstance create_instance;
    VkInstance instance;
    uint32_t count = 1;
    VkResult result;
    void *loader;
    bool good;

    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2 || rounds < 2) {
        printf("usage: %s <libvulkan.1.dylib> [<rounds>]\n", argv[0]);
        return 2;
    }
    alarm(WATCHDOG_SECONDS);
    if (!(loader = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)) ||
        !(get_instance_proc = (PFN_vkGetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr"))) {
        printf("vksparseunmap: cannot load %s: %s\n", argv[1], dlerror());
        return 2;
    }
    create_instance = (PFN_vkCreateInstance)get_instance_proc(NULL, "vkCreateInstance");
    CHECK(create_instance(&info, NULL, &instance));
#define LOAD(name)                                                                                 \
    if (!(name = (PFN_##name)get_instance_proc(instance, #name))) {                                \
        printf("vksparseunmap: the loader has no %s\n", #name);                                    \
        return 2;                                                                                  \
    }
    FUNCS(LOAD)
#undef LOAD
    result = vkEnumeratePhysicalDevices(instance, &count, &physical_device);
    if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || !count) {
        printf("vksparseunmap: no device: %d\n", result);
        return 2;
    }
    vkGetPhysicalDeviceMemoryProperties(physical_device, &memory_properties);
    create_gpu(&gpu, rounds);
    good = run(&gpu, MODE_BUFFER, rounds);
    good = run(&gpu, MODE_IMAGE, rounds) && good;
    /* The process exit frees what the devices hold. */
    fflush(stdout);
    _exit(good ? 0 : 1);
}
