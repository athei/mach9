/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/postinput.m under the bundled wine, with compatdb's vulkan_capture, to
 * check how vkQueuePresentKHR reads the capture keys:
 *
 *   capturekeys window|thread
 *
 * window: one thread handles the messages of a window and presents to it. It
 * waits between the two, as a program does that renders in between, so events of
 * the window wait when it presents. It prints "capturekeys ready", and postinput
 * drags an edge of the window. No window procedure may run inside a present:
 * win32u used to handle the waiting events there when it read the keys, with a
 * lock held that vkDestroyDevice and the next present take (mach9 #639).
 *
 * thread: a second thread without a window presents.
 *
 * Then it prints "capturekeys waits for the keys", postinput presses
 * Ctrl+Shift+P once, and one capture has to appear in the folder "captures" next
 * to the program.
 *
 * It prints what came, and "capturekeys <mode> ok" and exits with 0. It exits
 * with 1 when a check or a call failed, and with 3 when no resize came. */

#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>

#include <stdio.h>
#include <string.h>

#define PREFIX "wine-build smoke test: aarch64 "

#define MAX_IMAGES 8
/* Milliseconds: about two steps of postinput's drag, so that each present of
 * the drag finds events waiting. */
#define RENDER_TIME 30
/* postinput gives up before these */
#define RESIZE_WAIT 15000
#define KEYS_WAIT 12000
/* how long to look for a second capture after the first: win32u starts none
 * within two seconds */
#define SECOND_WAIT 3000

#define FUNCS(X) \
    X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkCreateDevice) \
    X(vkGetDeviceQueue) X(vkCreateWin32SurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkCreateSemaphore) X(vkCreateFence) X(vkWaitForFences) \
    X(vkResetFences) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdClearColorImage) X(vkDeviceWaitIdle) \
    X(vkDestroySurfaceKHR)
#define DECLARE(name) static PFN_##name p_##name;
FUNCS(DECLARE)

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkImage images[MAX_IMAGES];
static VkSemaphore acquired, rendered[MAX_IMAGES];
static VkCommandBuffer commands;
static VkFence fence;

static volatile LONG presents, quit;
static DWORD presenting; /* the thread inside vkQueuePresentKHR */
static unsigned int inside, sizes;
static UINT inside_msg;
static BOOL ended;

static void fail(const char *what, int result)
{
    printf(PREFIX "capturekeys failed: %s, result %d (error %lu)\n", what, result, GetLastError());
    fflush(stdout);
    ExitProcess(1);
}

static void check(const char *what, VkResult result)
{
    if (result) fail(what, result);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (presenting == GetCurrentThreadId())
    {
        if (!inside++) inside_msg = msg;
    }
    if (msg == WM_SIZE) sizes++;
    if (msg == WM_EXITSIZEMOVE) ended = TRUE;
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static void create_device(HWND hwnd)
{
    static const char *instance_extensions[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    static const char *device_extensions[] = {"VK_KHR_swapchain"};
    static const float priority = 1.0f;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo instance_info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
        .enabledExtensionCount = 2, .ppEnabledExtensionNames = instance_extensions};
    VkWin32SurfaceCreateInfoKHR surface_info = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, .hwnd = hwnd};
    VkDeviceQueueCreateInfo queue_info = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
        .pQueuePriorities = &priority};
    VkDeviceCreateInfo device_info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info, .enabledExtensionCount = 1, .ppEnabledExtensionNames = device_extensions};
    VkSemaphoreCreateInfo semaphore_info = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkCommandPoolCreateInfo pool_info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandBufferAllocateInfo commands_info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandBufferCount = 1};
    PFN_vkGetInstanceProcAddr get_proc;
    PFN_vkCreateInstance create_instance;
    VkQueueFamilyProperties family;
    VkCommandPool pool;
    VkBool32 supported;
    uint32_t count = 1;
    HMODULE vulkan;
    VkResult res;
    int i;

    if (!(vulkan = LoadLibraryA("vulkan-1.dll"))) fail("LoadLibrary of vulkan-1.dll", 0);
    get_proc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vulkan, "vkGetInstanceProcAddr");
    create_instance = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
    check("vkCreateInstance", create_instance(&instance_info, NULL, &instance));
#define LOAD(name) if (!(p_##name = (PFN_##name)get_proc(instance, #name))) fail("vkGetInstanceProcAddr of " #name, 0);
    FUNCS(LOAD)

    res = p_vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((res && res != VK_INCOMPLETE) || !count) fail("vkEnumeratePhysicalDevices", res);
    count = 1;
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    if (!count || !(family.queueFlags & VK_QUEUE_GRAPHICS_BIT)) fail("no graphics queue in family 0", 0);
    check("vkCreateDevice", p_vkCreateDevice(physical, &device_info, NULL, &device));
    p_vkGetDeviceQueue(device, 0, 0, &queue);
    check("vkCreateWin32SurfaceKHR", p_vkCreateWin32SurfaceKHR(instance, &surface_info, NULL, &surface));
    check("vkGetPhysicalDeviceSurfaceSupportKHR",
          p_vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface, &supported));
    if (!supported) fail("family 0 cannot present", 0);
    check("vkCreateSemaphore", p_vkCreateSemaphore(device, &semaphore_info, NULL, &acquired));
    for (i = 0; i < MAX_IMAGES; i++)
        check("vkCreateSemaphore", p_vkCreateSemaphore(device, &semaphore_info, NULL, &rendered[i]));
    check("vkCreateFence", p_vkCreateFence(device, &fence_info, NULL, &fence));
    check("vkCreateCommandPool", p_vkCreateCommandPool(device, &pool_info, NULL, &pool));
    commands_info.commandPool = pool;
    check("vkAllocateCommandBuffers", p_vkAllocateCommandBuffers(device, &commands_info, &commands));
}

/* Make the swapchain for the window's size, in place of the one before. */
static BOOL create_swapchain(void)
{
    VkSwapchainCreateInfoKHR info = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .imageArrayLayers = 1, .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, .presentMode = VK_PRESENT_MODE_FIFO_KHR,
        .oldSwapchain = swapchain};
    VkSurfaceCapabilitiesKHR caps;
    VkSurfaceFormatKHR format;
    uint32_t count = 1;
    VkResult res;

    check("vkDeviceWaitIdle", p_vkDeviceWaitIdle(device));
    check("vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
          p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    if (!caps.currentExtent.width || !caps.currentExtent.height) return FALSE;
    res = p_vkGetPhysicalDeviceSurfaceFormatsKHR(physical, surface, &count, &format);
    if ((res && res != VK_INCOMPLETE) || !count) fail("vkGetPhysicalDeviceSurfaceFormatsKHR", res);
    info.minImageCount = caps.minImageCount;
    info.imageFormat = format.format;
    info.imageColorSpace = format.colorSpace;
    info.imageExtent = caps.currentExtent;
    info.preTransform = caps.currentTransform;
    check("vkCreateSwapchainKHR", p_vkCreateSwapchainKHR(device, &info, NULL, &swapchain));
    if (info.oldSwapchain) p_vkDestroySwapchainKHR(device, info.oldSwapchain, NULL);
    count = MAX_IMAGES;
    check("vkGetSwapchainImagesKHR", p_vkGetSwapchainImagesKHR(device, swapchain, &count, images));
    return TRUE;
}

static void transition(VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};

    p_vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL,
                           0, NULL, 1, &barrier);
}

/* Present a green frame. */
static void present(void)
{
    static const VkClearColorValue green = {{0.0f, 1.0f, 0.0f, 1.0f}};
    static const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    static const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    static BOOL current;
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &acquired,
        .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &commands, .signalSemaphoreCount = 1};
    VkPresentInfoKHR info = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .swapchainCount = 1,
        .pSwapchains = &swapchain};
    uint32_t index;
    VkResult res;

    if (!current && !(current = create_swapchain())) return;
    check("vkWaitForFences", p_vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
    res = p_vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
    if (res == VK_ERROR_OUT_OF_DATE_KHR)
    {
        current = FALSE;
        return;
    }
    if (res && res != VK_SUBOPTIMAL_KHR) fail("vkAcquireNextImageKHR", res);
    check("vkResetFences", p_vkResetFences(device, 1, &fence));

    check("vkBeginCommandBuffer", p_vkBeginCommandBuffer(commands, &begin));
    transition(images[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    p_vkCmdClearColorImage(commands, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &green, 1, &range);
    transition(images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    check("vkEndCommandBuffer", p_vkEndCommandBuffer(commands));
    submit.pSignalSemaphores = info.pWaitSemaphores = &rendered[index];
    check("vkQueueSubmit", p_vkQueueSubmit(queue, 1, &submit, fence));

    info.pImageIndices = &index;
    presenting = GetCurrentThreadId();
    res = p_vkQueuePresentKHR(queue, &info);
    presenting = 0;
    if (res == VK_ERROR_OUT_OF_DATE_KHR || res == VK_SUBOPTIMAL_KHR) current = FALSE;
    else check("vkQueuePresentKHR", res);
    InterlockedIncrement(&presents);
}

static DWORD WINAPI present_thread(void *arg)
{
    while (!quit)
    {
        Sleep(RENDER_TIME / 2);
        present();
    }
    return 0;
}

/* Handle messages for a time, and present as well unless a thread does. */
static void run(DWORD time, BOOL thread, const BOOL *done)
{
    DWORD start = GetTickCount();
    MSG msg;

    while (GetTickCount() - start < time && !(done && *done))
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
        Sleep(thread ? 5 : RENDER_TIME);
        if (!thread) present();
    }
}

/* The captures in the folder that compatdb.so made next to the program. */
static unsigned int count_captures(void)
{
    char path[MAX_PATH];
    WIN32_FIND_DATAA data;
    unsigned int count = 0;
    HANDLE find;

    GetModuleFileNameA(NULL, path, sizeof(path) - sizeof("captures\\*.gfxr"));
    strcpy(strrchr(path, '\\') + 1, "captures\\*.gfxr");
    if ((find = FindFirstFileA(path, &data)) == INVALID_HANDLE_VALUE) return 0;
    do count++; while (FindNextFileA(find, &data));
    FindClose(find);
    return count;
}

int main(int argc, char **argv)
{
    BOOL threaded = argc == 2 && !strcmp(argv[1], "thread");
    HANDLE thread = NULL;
    WNDCLASSA wc = {0};
    unsigned int before, captures = 0, i;
    HWND hwnd;

    if (argc != 2 || (!threaded && strcmp(argv[1], "window")))
    {
        fprintf(stderr, "usage: capturekeys window|thread\n");
        return 2;
    }
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "capturekeys";
    if (!RegisterClassA(&wc)) fail("RegisterClass", 0);
    if (!(hwnd = CreateWindowExA(0, "capturekeys", "capturekeys", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 200, 200, 400, 300,
                                 NULL, NULL, wc.hInstance, NULL)))
        fail("CreateWindowEx", 0);
    SetForegroundWindow(hwnd);
    create_device(hwnd);
    if (threaded && !(thread = CreateThread(NULL, 0, present_thread, NULL, 0, NULL))) fail("CreateThread", 0);
    before = count_captures();
    run(500, threaded, NULL);

    if (!threaded)
    {
        sizes = 0;
        printf(PREFIX "capturekeys ready\n");
        fflush(stdout);
        run(RESIZE_WAIT, FALSE, &ended);
        if (!ended || !sizes)
        {
            printf(PREFIX "capturekeys failed: no resize\n");
            return 3;
        }
    }

    printf(PREFIX "capturekeys waits for the keys\n");
    fflush(stdout);
    for (i = 0; i < KEYS_WAIT / 100 && !captures; i++)
    {
        run(100, threaded, NULL);
        captures = count_captures() - before;
    }
    if (captures) run(SECOND_WAIT, threaded, NULL);
    captures = count_captures() - before;

    quit = 1;
    if (thread && WaitForSingleObject(thread, 2000)) fail("the present thread did not end", 0);
    p_vkDeviceWaitIdle(device);
    p_vkDestroySwapchainKHR(device, swapchain, NULL);
    p_vkDestroySurfaceKHR(instance, surface, NULL);

    printf(PREFIX "capturekeys: %ld presents, %u WM_SIZE, %u messages inside a present, %u captures\n", presents, sizes,
           inside, captures);
    if (inside)
    {
        printf(PREFIX "capturekeys failed: a window procedure ran inside vkQueuePresentKHR, first with message %#x\n",
               inside_msg);
        return 1;
    }
    if (captures != 1)
    {
        printf(PREFIX "capturekeys failed: not one capture\n");
        return 1;
    }
    printf(PREFIX "capturekeys %s ok\n", argv[1]);
    return 0;
}
