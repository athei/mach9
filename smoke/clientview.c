/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/wincapture.c under the bundled wine to check what a window shows that a
 * program both presents to and draws into with GDI:
 *
 *   clientview vulkan|d3d9|d3d11|d3d12 <case> <quit file>
 *
 * A present shows the window's client view, and a flush of what GDI drew hides
 * it again once nothing presents through it any more. The cases:
 *
 *   idle       one frame, then GDI fills the window and a caret blinks in it. The
 *              frame has to stay, also when no other one comes: a flush used to
 *              hide the view of a Vulkan swapchain until its next present, so a
 *              caret made the window flash (mach9 #714)
 *   replaced   as idle, after a second swapchain took over from the first
 *              (vulkan)
 *   reopened   as idle, and then the swapchain is destroyed and a new one made
 *              without a frame, as some programs do for a new size. The old
 *              frame has to stay until the next one (vulkan)
 *   child      as idle, with a child window over the right half that GDI draws
 *              into. The child has to show there, and the frame next to it
 *              (vulkan)
 *   first      a swapchain without a frame. What GDI draws has to show
 *   destroyed  one frame, then the swapchain is destroyed, and the device in
 *              Direct3D. What GDI draws after that has to show
 *   again      as first, with a new surface and swapchain in a window whose
 *              earlier ones, now destroyed, showed a frame (vulkan)
 *   retired    as replaced, and then the second swapchain is destroyed too, but
 *              not the surface. What GDI draws after that has to show (vulkan)
 *   covered    one frame, then GDI draws, and then the swapchain and the surface
 *              are destroyed. What GDI drew before has to show (vulkan)
 *   device     as covered, with only the device destroyed (vulkan)
 *   surface    as covered, with only the surface destroyed (vulkan)
 *   layered    one frame, then UpdateLayeredWindow. Its bitmap has to show
 *              (vulkan)
 *
 * What has to show is green in the left half of the window and blue in the right
 * one. Anything else is red, and in the case child the frame is green in both
 * halves. The program prints "clientview
 * <api> <case> drawing", on which wincapture captures the window and creates the
 * quit file, and then "clientview <api> <case> ok". It exits with 0, or with 1
 * when a call failed. */

#define COBJMACROS
#define INITGUID
#define WIDL_C_INLINE_WRAPPERS
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <vulkan/vulkan.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PREFIX "wine-build smoke test: aarch64 clientview "

#define WIDTH 320
#define HEIGHT 200
#define MAX_IMAGES 8

/* Milliseconds */
#define SETTLE 300
#define QUIT_WAIT 15000

/* B8G8R8A8 */
#define RED 0xffff0000
#define GREEN 0xff00ff00
#define BLUE 0xff0000ff

struct api
{
    const char *name;
    void (*create)(HWND hwnd);
    void (*present)(uint32_t left, uint32_t right);
    void (*destroy)(void);
};

static const char *api_name, *case_name;

static void fail(const char *what, HRESULT hr)
{
    printf(PREFIX "%s %s failed: %s (%#lx, error %lu)\n", api_name, case_name, what, hr, GetLastError());
    fflush(stdout);
    ExitProcess(1);
}

static void check(const char *what, HRESULT hr)
{
    if (hr) fail(what, hr);
}

/* Vulkan */

#define FUNCS(X) \
    X(vkDestroyDevice) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkGetDeviceQueue) \
    X(vkCreateWin32SurfaceKHR) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkQueueWaitIdle) \
    X(vkCreateFence) X(vkWaitForFences) X(vkResetFences) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyBufferToImage) \
    X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkMapMemory)
#define DECLARE(name) static PFN_##name p_##name;
FUNCS(DECLARE)

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkCommandBuffer commands;
static VkFence fence;
static VkBuffer buffer;
static uint32_t *pixels;

static void create_vulkan_device(void)
{
    static const char *instance_extensions[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    static const char *device_extensions[] = {"VK_KHR_swapchain"};
    static const float priority = 1.0f;
    static const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkInstanceCreateInfo instance_info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .enabledExtensionCount = 2,
        .ppEnabledExtensionNames = instance_extensions};
    VkDeviceQueueCreateInfo queue_info = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
        .pQueuePriorities = &priority};
    VkDeviceCreateInfo device_info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info, .enabledExtensionCount = 1, .ppEnabledExtensionNames = device_extensions};
    VkFenceCreateInfo fence_info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkCommandPoolCreateInfo pool_info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandBufferAllocateInfo commands_info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandBufferCount = 1};
    VkBufferCreateInfo buffer_info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = WIDTH * HEIGHT * 4,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    VkMemoryAllocateInfo memory_info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    VkPhysicalDeviceMemoryProperties types;
    VkMemoryRequirements needs;
    PFN_vkGetInstanceProcAddr get_proc;
    PFN_vkCreateInstance create_instance;
    VkDeviceMemory memory;
    VkCommandPool pool;
    uint32_t count = 1, type;
    VkResult result;

    get_proc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(LoadLibraryA("vulkan-1.dll"), "vkGetInstanceProcAddr");
    if (!get_proc) fail("vulkan-1.dll", 0);
    create_instance = (PFN_vkCreateInstance)(void *)get_proc(NULL, "vkCreateInstance");
    check("vkCreateInstance", create_instance(&instance_info, NULL, &instance));
#define LOAD(name) if (!(p_##name = (PFN_##name)(void *)get_proc(instance, #name))) fail(#name, 0);
    FUNCS(LOAD)

    result = p_vkEnumeratePhysicalDevices(instance, &count, &physical);
    if ((result && result != VK_INCOMPLETE) || !count) fail("vkEnumeratePhysicalDevices", result);
    check("vkCreateDevice", p_vkCreateDevice(physical, &device_info, NULL, &device));
    p_vkGetDeviceQueue(device, 0, 0, &queue);
    check("vkCreateFence", p_vkCreateFence(device, &fence_info, NULL, &fence));
    check("vkCreateCommandPool", p_vkCreateCommandPool(device, &pool_info, NULL, &pool));
    commands_info.commandPool = pool;
    check("vkAllocateCommandBuffers", p_vkAllocateCommandBuffers(device, &commands_info, &commands));

    check("vkCreateBuffer", p_vkCreateBuffer(device, &buffer_info, NULL, &buffer));
    p_vkGetBufferMemoryRequirements(device, buffer, &needs);
    p_vkGetPhysicalDeviceMemoryProperties(physical, &types);
    for (type = 0; type < types.memoryTypeCount; type++)
        if ((needs.memoryTypeBits & (1u << type)) && (types.memoryTypes[type].propertyFlags & host) == host) break;
    if (type == types.memoryTypeCount) fail("no host visible memory", 0);
    memory_info.allocationSize = needs.size;
    memory_info.memoryTypeIndex = type;
    check("vkAllocateMemory", p_vkAllocateMemory(device, &memory_info, NULL, &memory));
    check("vkBindBufferMemory", p_vkBindBufferMemory(device, buffer, memory, 0));
    check("vkMapMemory", p_vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, (void **)&pixels));
}

static void create_vulkan_swapchain(void)
{
    VkSwapchainCreateInfoKHR info = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageExtent = {WIDTH, HEIGHT}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE, .oldSwapchain = swapchain};
    VkSurfaceCapabilitiesKHR caps;

    check("vkGetPhysicalDeviceSurfaceCapabilitiesKHR",
          p_vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, surface, &caps));
    info.minImageCount = caps.minImageCount;
    info.preTransform = caps.currentTransform;
    check("vkCreateSwapchainKHR", p_vkCreateSwapchainKHR(device, &info, NULL, &swapchain));
    if (info.oldSwapchain) p_vkDestroySwapchainKHR(device, info.oldSwapchain, NULL);
}

static void vulkan_create(HWND hwnd)
{
    VkWin32SurfaceCreateInfoKHR info = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, .hwnd = hwnd};
    VkBool32 supported = VK_FALSE;

    if (!device) create_vulkan_device();
    info.hinstance = GetModuleHandleA(NULL);
    check("vkCreateWin32SurfaceKHR", p_vkCreateWin32SurfaceKHR(instance, &info, NULL, &surface));
    p_vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface, &supported);
    if (!supported) fail("no present support", 0);
    create_vulkan_swapchain();
}

static void vulkan_present(uint32_t left, uint32_t right)
{
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkImageMemoryBarrier barrier = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {WIDTH, HEIGHT, 1}};
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
    VkPresentInfoKHR present = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .swapchainCount = 1, .pSwapchains = &swapchain};
    VkImage images[MAX_IMAGES];
    uint32_t count = MAX_IMAGES, index, i;

    for (i = 0; i < WIDTH * HEIGHT; i++) pixels[i] = i % WIDTH < WIDTH / 2 ? left : right;
    check("vkGetSwapchainImagesKHR", p_vkGetSwapchainImagesKHR(device, swapchain, &count, images));
    check("vkAcquireNextImageKHR", p_vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, VK_NULL_HANDLE, fence, &index));
    check("vkWaitForFences", p_vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX));
    check("vkResetFences", p_vkResetFences(device, 1, &fence));

    check("vkBeginCommandBuffer", p_vkBeginCommandBuffer(commands, &begin));
    barrier.image = images[index];
    p_vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
                           0, NULL, 1, &barrier);
    p_vkCmdCopyBufferToImage(commands, buffer, images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    p_vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL,
                           0, NULL, 1, &barrier);
    check("vkEndCommandBuffer", p_vkEndCommandBuffer(commands));
    check("vkQueueSubmit", p_vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    check("vkQueueWaitIdle", p_vkQueueWaitIdle(queue));
    present.pImageIndices = &index;
    check("vkQueuePresentKHR", p_vkQueuePresentKHR(queue, &present));
}

static void vulkan_destroy(void)
{
    check("vkQueueWaitIdle", p_vkQueueWaitIdle(queue));
    p_vkDestroySwapchainKHR(device, swapchain, NULL);
    p_vkDestroySurfaceKHR(instance, surface, NULL);
    swapchain = VK_NULL_HANDLE;
}

/* Direct3D 9 */

static IDirect3DDevice9 *device9;

static void d3d9_create(HWND hwnd)
{
    D3DPRESENT_PARAMETERS params = {.BackBufferWidth = WIDTH, .BackBufferHeight = HEIGHT,
        .BackBufferFormat = D3DFMT_X8R8G8B8, .SwapEffect = D3DSWAPEFFECT_DISCARD, .Windowed = TRUE};
    IDirect3D9 *d3d9 = Direct3DCreate9(D3D_SDK_VERSION);

    if (!d3d9) fail("Direct3DCreate9", 0);
    params.hDeviceWindow = hwnd;
    check("CreateDevice", IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd,
                                                  D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, &device9));
    IDirect3D9_Release(d3d9);
}

static void d3d9_present(uint32_t left, uint32_t right)
{
    static const D3DRECT half = {WIDTH / 2, 0, WIDTH, HEIGHT};

    check("Clear", IDirect3DDevice9_Clear(device9, 0, NULL, D3DCLEAR_TARGET, left, 1.0f, 0));
    check("Clear", IDirect3DDevice9_Clear(device9, 1, &half, D3DCLEAR_TARGET, right, 1.0f, 0));
    check("Present", IDirect3DDevice9_Present(device9, NULL, NULL, NULL, NULL));
}

static void d3d9_destroy(void)
{
    if (IDirect3DDevice9_Release(device9)) fail("the device stays", 0);
}

/* Direct3D 11 */

static ID3D11Device *device11;
static ID3D11DeviceContext *context11;
static IDXGISwapChain *swapchain11;

static void d3d11_create(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC desc = {.BufferDesc = {.Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_B8G8R8A8_UNORM},
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2, .Windowed = TRUE,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};

    desc.OutputWindow = hwnd;
    check("D3D11CreateDeviceAndSwapChain",
          D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &desc,
                                        &swapchain11, &device11, NULL, &context11));
}

static void d3d11_present(uint32_t left, uint32_t right)
{
    static uint32_t data[WIDTH * HEIGHT];
    ID3D11Texture2D *texture;
    unsigned int i;

    for (i = 0; i < WIDTH * HEIGHT; i++) data[i] = i % WIDTH < WIDTH / 2 ? left : right;
    check("GetBuffer", IDXGISwapChain_GetBuffer(swapchain11, 0, &IID_ID3D11Texture2D, (void **)&texture));
    ID3D11DeviceContext_UpdateSubresource(context11, (ID3D11Resource *)texture, 0, NULL, data, WIDTH * 4, 0);
    ID3D11Texture2D_Release(texture);
    check("Present", IDXGISwapChain_Present(swapchain11, 1, 0));
}

static void d3d11_destroy(void)
{
    ID3D11DeviceContext_ClearState(context11);
    IDXGISwapChain_Release(swapchain11);
    ID3D11DeviceContext_Release(context11);
    if (ID3D11Device_Release(device11)) fail("the device stays", 0);
}

/* Direct3D 12 */

static ID3D12Device *device12;
static ID3D12CommandQueue *queue12;
static ID3D12Fence *fence12;
static IDXGISwapChain3 *swapchain12;

static void d3d12_create(HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {.Width = WIDTH, .Height = HEIGHT, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc = {1, 0}, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
        .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD};
    D3D12_COMMAND_QUEUE_DESC queue_desc = {.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    PFN_D3D12_CREATE_DEVICE create_device;
    IDXGISwapChain1 *swapchain1;
    IDXGIFactory2 *factory;

    /* not every Direct3D tree has a d3d12.dll to import */
    create_device = (PFN_D3D12_CREATE_DEVICE)(void *)GetProcAddress(LoadLibraryA("d3d12.dll"), "D3D12CreateDevice");
    if (!create_device) fail("d3d12.dll", 0);
    check("CreateDXGIFactory1", CreateDXGIFactory1(&IID_IDXGIFactory2, (void **)&factory));
    check("D3D12CreateDevice", create_device(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device12));
    check("CreateCommandQueue", ID3D12Device_CreateCommandQueue(device12, &queue_desc, &IID_ID3D12CommandQueue,
                                                                (void **)&queue12));
    check("CreateFence", ID3D12Device_CreateFence(device12, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence,
                                                  (void **)&fence12));
    check("CreateSwapChainForHwnd", IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)queue12, hwnd, &desc,
                                                                         NULL, NULL, &swapchain1));
    check("IDXGISwapChain3", IDXGISwapChain1_QueryInterface(swapchain1, &IID_IDXGISwapChain3, (void **)&swapchain12));
    IDXGISwapChain1_Release(swapchain1);
    IDXGIFactory2_Release(factory);
}

static void d3d12_wait(UINT64 value)
{
    check("Signal", ID3D12CommandQueue_Signal(queue12, fence12, value));
    check("SetEventOnCompletion", ID3D12Fence_SetEventOnCompletion(fence12, value, NULL));
}

static void d3d12_present(uint32_t left, uint32_t right)
{
    static const D3D12_RECT half = {WIDTH / 2, 0, WIDTH, HEIGHT};
    const float left_color[4] = {(left >> 16 & 0xff) / 255.0f, (left >> 8 & 0xff) / 255.0f, (left & 0xff) / 255.0f, 1.0f};
    const float right_color[4] = {(right >> 16 & 0xff) / 255.0f, (right >> 8 & 0xff) / 255.0f, (right & 0xff) / 255.0f, 1.0f};
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc = {.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
    D3D12_RESOURCE_BARRIER barrier = {.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION};
    D3D12_CPU_DESCRIPTOR_HANDLE view;
    ID3D12CommandAllocator *allocator;
    ID3D12GraphicsCommandList *list;
    ID3D12DescriptorHeap *heap;
    ID3D12Resource *target;

    check("GetBuffer", IDXGISwapChain3_GetBuffer(swapchain12, IDXGISwapChain3_GetCurrentBackBufferIndex(swapchain12),
                                                 &IID_ID3D12Resource, (void **)&target));
    check("CreateDescriptorHeap", ID3D12Device_CreateDescriptorHeap(device12, &heap_desc, &IID_ID3D12DescriptorHeap,
                                                                    (void **)&heap));
    view = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(heap);
    ID3D12Device_CreateRenderTargetView(device12, target, NULL, view);
    check("CreateCommandAllocator", ID3D12Device_CreateCommandAllocator(device12, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                                        &IID_ID3D12CommandAllocator, (void **)&allocator));
    check("CreateCommandList", ID3D12Device_CreateCommandList(device12, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator,
                                                              NULL, &IID_ID3D12GraphicsCommandList, (void **)&list));
    barrier.Transition.pResource = target;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, view, left_color, 0, NULL);
    ID3D12GraphicsCommandList_ClearRenderTargetView(list, view, right_color, 1, &half);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
    check("Close", ID3D12GraphicsCommandList_Close(list));
    ID3D12CommandQueue_ExecuteCommandLists(queue12, 1, (ID3D12CommandList **)&list);
    check("Present", IDXGISwapChain3_Present(swapchain12, 1, 0));
    d3d12_wait(1);
    ID3D12GraphicsCommandList_Release(list);
    ID3D12CommandAllocator_Release(allocator);
    ID3D12DescriptorHeap_Release(heap);
    ID3D12Resource_Release(target);
}

static void d3d12_destroy(void)
{
    d3d12_wait(2);
    IDXGISwapChain3_Release(swapchain12);
    ID3D12Fence_Release(fence12);
    ID3D12CommandQueue_Release(queue12);
    ID3D12Device_Release(device12);
}

static const struct api apis[] =
{
    {"vulkan", vulkan_create, vulkan_present, vulkan_destroy},
    {"d3d9", d3d9_create, d3d9_present, d3d9_destroy},
    {"d3d11", d3d11_create, d3d11_present, d3d11_destroy},
    {"d3d12", d3d12_create, d3d12_present, d3d12_destroy},
};

/* Handle messages for some milliseconds, or, with a file, until it exists. */
static void pump(DWORD timeout, const char *file)
{
    DWORD start = GetTickCount();
    MSG msg;

    while (GetTickCount() - start < timeout)
    {
        if (file && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) return;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 20, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
    }
    if (file) fail("timed out waiting for the quit file", 0);
}

static void draw_gdi(HWND hwnd, COLORREF left, COLORREF right)
{
    const RECT halves[] = {{0, 0, WIDTH / 2, HEIGHT}, {WIDTH / 2, 0, WIDTH, HEIGHT}};
    HBRUSH brushes[] = {CreateSolidBrush(left), CreateSolidBrush(right)};
    HDC hdc = GetDC(hwnd);
    int i;

    for (i = 0; i < 2; i++)
    {
        FillRect(hdc, &halves[i], brushes[i]);
        DeleteObject(brushes[i]);
    }
    ReleaseDC(hwnd, hdc);
    GdiFlush();
}

/* UpdateLayeredWindow with green in the left half and blue in the right one */
static void draw_layered(HWND hwnd)
{
    BITMAPINFO info = {{sizeof(info.bmiHeader), WIDTH, -HEIGHT, 1, 32, BI_RGB}};
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    HDC hdc = CreateCompatibleDC(NULL);
    SIZE size = {WIDTH, HEIGHT};
    POINT origin = {0, 0};
    HBITMAP bitmap;
    uint32_t *bits;
    int i;

    if (!(bitmap = CreateDIBSection(hdc, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0))) fail("CreateDIBSection", 0);
    for (i = 0; i < WIDTH * HEIGHT; i++) bits[i] = i % WIDTH < WIDTH / 2 ? GREEN : BLUE;
    SelectObject(hdc, bitmap);
    SetWindowLongA(hwnd, GWL_EXSTYLE, GetWindowLongA(hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
    if (!UpdateLayeredWindow(hwnd, NULL, NULL, &size, hdc, &origin, 0, &blend, ULW_ALPHA)) fail("UpdateLayeredWindow", 0);
    DeleteDC(hdc);
    DeleteObject(bitmap);
}

/* The frame has to show in the cases before FIRST, and what GDI draws in the others. */
enum {IDLE, REPLACED, REOPENED, CHILD, FIRST, DESTROYED, AGAIN, RETIRED, COVERED, DEVICE, SURFACE, LAYERED};

int main(int argc, char **argv)
{
    static const char *cases[] = {"idle", "replaced", "reopened", "child", "first", "destroyed", "again", "retired",
                                  "covered", "device", "surface", "layered"};
    const struct api *api = NULL;
    WNDCLASSA wc = {0};
    HWND hwnd, child;
    BOOL frame;
    size_t i;
    int which = -1;

    for (i = 0; argc == 4 && i < ARRAYSIZE(apis); i++) if (!strcmp(argv[1], apis[i].name)) api = &apis[i];
    for (i = 0; argc == 4 && i < ARRAYSIZE(cases); i++) if (!strcmp(argv[2], cases[i])) which = i;
    if (!api || which < 0 || (api != apis && which != IDLE && which != FIRST && which != DESTROYED))
    {
        fprintf(stderr, "usage: clientview vulkan|d3d9|d3d11|d3d12 idle|first|destroyed <quit file>\n"
                        "       clientview vulkan replaced|reopened|child|again|retired|covered|device|surface|layered "
                        "<quit file>\n");
        return 2;
    }
    api_name = api->name;
    case_name = cases[which];
    frame = which < FIRST;

    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "clientview";
    if (!RegisterClassA(&wc)) fail("RegisterClass", 0);
    if (!(hwnd = CreateWindowExA(0, "clientview", "clientview", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 100, 100,
                                 WIDTH, HEIGHT, NULL, NULL, wc.hInstance, NULL)))
        fail("CreateWindowEx", 0);
    pump(SETTLE, NULL);

    api->create(hwnd);
    if (which == REPLACED || which == RETIRED)
    {
        api->present(RED, RED);
        create_vulkan_swapchain();
    }
    /* one color where the child goes: wincapture captures again while both halves have the same one */
    if (which == CHILD) api->present(GREEN, GREEN);
    else if (which != FIRST) api->present(frame ? GREEN : RED, frame ? BLUE : RED);
    /* DXMT's frames reach the window through its messages */
    pump(SETTLE, NULL);

    if (which == COVERED || which == DEVICE || which == SURFACE)
    {
        draw_gdi(hwnd, RGB(0, 255, 0), RGB(0, 0, 255));
        pump(SETTLE, NULL);
    }
    if (which == RETIRED || which == DEVICE || which == SURFACE) check("vkQueueWaitIdle", p_vkQueueWaitIdle(queue));
    if (which == DESTROYED || which == AGAIN || which == COVERED) api->destroy();
    else if (which == RETIRED) p_vkDestroySwapchainKHR(device, swapchain, NULL);
    else if (which == DEVICE) p_vkDestroyDevice(device, NULL);
    else if (which == SURFACE) p_vkDestroySurfaceKHR(instance, surface, NULL);
    if (which == AGAIN) api->create(hwnd);

    if (frame)
    {
        draw_gdi(hwnd, RGB(255, 0, 0), RGB(255, 0, 0));
        if (!CreateCaret(hwnd, NULL, 2, 20) || !ShowCaret(hwnd)) fail("CreateCaret", 0);
    }
    else if (which == LAYERED) draw_layered(hwnd);
    else if (which < COVERED) draw_gdi(hwnd, RGB(0, 255, 0), RGB(0, 0, 255));
    if (which == CHILD)
    {
        if (!(child = CreateWindowExA(0, "clientview", "child", WS_CHILD | WS_VISIBLE, WIDTH / 2, 0, WIDTH / 2, HEIGHT,
                                      hwnd, NULL, wc.hInstance, NULL)))
            fail("CreateWindowEx", 0);
        draw_gdi(child, RGB(0, 0, 255), RGB(0, 0, 255));
    }
    pump(SETTLE, NULL);
    if (which == REOPENED)
    {
        check("vkQueueWaitIdle", p_vkQueueWaitIdle(queue));
        p_vkDestroySwapchainKHR(device, swapchain, NULL);
        swapchain = VK_NULL_HANDLE;
        create_vulkan_swapchain();
        pump(SETTLE, NULL);
    }

    printf(PREFIX "%s %s drawing\n", api_name, case_name);
    fflush(stdout);
    pump(QUIT_WAIT, argv[3]);
    printf(PREFIX "%s %s ok\n", api_name, case_name);
    fflush(stdout);
    return 0;
}
