/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/wincapture.c under the bundled wine to check what a window shows that a
 * program both presents to and draws into with GDI:
 *
 *   clientview vulkan|opengl|glsingle|ddraw|d3d9|d3d11|d3d12 <case> <quit file>
 *
 * A present shows the window's client view, and a flush of what GDI drew hides
 * it again once nothing presents through it any more. For OpenGL that holds for a
 * program that draws with WGL itself, into a pixel format with a back buffer. The
 * formats without one (glsingle) promise that GDI can draw over OpenGL, and wined3d
 * on OpenGL, which DirectDraw always uses, keeps its context when a swapchain ends
 * and presents with GDI too, so there each flush hides the view. The cases:
 *
 *   idle       one frame, then GDI fills the window and a caret blinks in it. The
 *              frame has to stay, also when no other one comes: a flush used to
 *              hide the view of a Vulkan swapchain or an OpenGL context until its
 *              next present, so a caret made the window flash (mach9 #714, #718)
 *   released   as idle, with the context current only while the program draws
 *              (opengl)
 *   replaced   as idle, after a second swapchain took over from the first
 *              (vulkan)
 *   reopened   as idle, and then the swapchain is destroyed and a new one made
 *              without a frame, as some programs do for a new size. The old
 *              frame has to stay until the next one (vulkan)
 *   child      as idle, with a child window over the right half that GDI draws
 *              into. The child has to show there, and the frame next to it
 *              (vulkan, opengl)
 *   first      a swapchain without a frame. What GDI draws has to show
 *   over       one frame, then GDI draws while all of it is still there. That has
 *              to show (glsingle, ddraw, and d3d9 and d3d11 on wined3d's OpenGL)
 *   swapchain  as over, after only the swapchain was released and the device kept,
 *              which for Direct3D 9 is an additional swapchain, and for DirectDraw
 *              the primary surface (ddraw, and d3d9 and d3d11 on wined3d's OpenGL)
 *   ownformat  as over, in a window that the program gave the pixel format that
 *              wined3d chooses, whose number it prints (d3d9 on wined3d's OpenGL)
 *   returned   as over, with a second frame after the swapchain left the window and
 *              came back: the clipper is taken off and set again (ddraw)
 *   destroyed  one frame, then the swapchain is destroyed, and the device in
 *              Direct3D and the context in OpenGL. What GDI draws after that has
 *              to show
 *   thread     one frame of a thread that ends with its context current and not
 *              deleted. What GDI draws after that has to show (opengl)
 *   again      as first, with a new surface and swapchain in a window whose
 *              earlier ones, now destroyed, showed a frame (vulkan)
 *   retired    as replaced, and then the second swapchain is destroyed too, but
 *              not the surface. What GDI draws after that has to show (vulkan)
 *   covered    one frame, then GDI draws, and then the swapchain and the surface
 *              are destroyed, or the context. What GDI drew before has to show
 *              (vulkan, opengl)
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
#include <ddraw.h>
#include <d3d9.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <vulkan/vulkan.h>
#include <GL/gl.h>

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

/* The frame has to show in the cases before FIRST, and what GDI draws in the others. */
enum {IDLE, REPLACED, REOPENED, RELEASED, CHILD, FIRST, OVER, SWAPCHAIN, OWNFORMAT, RETURNED, DESTROYED, THREAD, AGAIN,
      RETIRED, COVERED, DEVICE, SURFACE, LAYERED};

#define COMMON_CASES (1u << IDLE | 1u << FIRST | 1u << DESTROYED)
#define OPENGL_CASES (COMMON_CASES | 1u << RELEASED | 1u << CHILD | 1u << THREAD | 1u << COVERED)
#define WINED3D_CASES (COMMON_CASES | 1u << OVER | 1u << SWAPCHAIN)
#define VULKAN_CASES (COMMON_CASES | 1u << REPLACED | 1u << REOPENED | 1u << CHILD | 1u << AGAIN | 1u << RETIRED | \
                      1u << COVERED | 1u << DEVICE | 1u << SURFACE | 1u << LAYERED)

struct api
{
    const char *name;
    unsigned int cases;
    void (*create)(HWND hwnd);
    void (*present)(uint32_t left, uint32_t right);
    void (*destroy)(void);
    void (*release)(void); /* the swapchain only */
    void (*again)(void); /* take the swapchain off the window and bring one back */
};

static const char *api_name, *case_name;
static int which = -1;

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

/* OpenGL */

static HWND gl_window;
static HDC gl_dc;
static HGLRC gl_context;

static void opengl_create(HWND hwnd)
{
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
        PFD_TYPE_RGBA, 24};

    gl_dc = GetDC(gl_window = hwnd);
    if (!SetPixelFormat(gl_dc, ChoosePixelFormat(gl_dc, &pfd), &pfd)) fail("SetPixelFormat", 0);
    if (!(gl_context = wglCreateContext(gl_dc)) || !wglMakeCurrent(gl_dc, gl_context)) fail("wglMakeCurrent", 0);
    printf(PREFIX "%s %s renderer %s\n", api_name, case_name, (const char *)glGetString(GL_RENDERER));
}

static void opengl_draw(uint32_t left, uint32_t right)
{
    glDisable(GL_SCISSOR_TEST);
    glClearColor((left >> 16 & 0xff) / 255.0f, (left >> 8 & 0xff) / 255.0f, (left & 0xff) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(WIDTH / 2, 0, WIDTH / 2, HEIGHT);
    glClearColor((right >> 16 & 0xff) / 255.0f, (right >> 8 & 0xff) / 255.0f, (right & 0xff) / 255.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

static void opengl_present(uint32_t left, uint32_t right)
{
    opengl_draw(left, right);
    if (!SwapBuffers(gl_dc)) fail("SwapBuffers", 0);
}

static void opengl_destroy(void)
{
    if (!wglMakeCurrent(NULL, NULL) || !wglDeleteContext(gl_context)) fail("wglDeleteContext", 0);
    ReleaseDC(gl_window, gl_dc);
}

/* Draw into a pixel format without a back buffer, which ChoosePixelFormat need not return. */
static void glsingle_create(HWND hwnd)
{
    static const DWORD flags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL;
    PIXELFORMATDESCRIPTOR pfd;
    int format = 0;

    gl_dc = GetDC(gl_window = hwnd);
    do
        if (!DescribePixelFormat(gl_dc, ++format, sizeof(pfd), &pfd)) fail("no single-buffered format", 0);
    while ((pfd.dwFlags & (flags | PFD_DOUBLEBUFFER)) != flags || pfd.iPixelType != PFD_TYPE_RGBA || pfd.cColorBits < 24);
    if (!SetPixelFormat(gl_dc, format, &pfd)) fail("SetPixelFormat", 0);
    if (!(gl_context = wglCreateContext(gl_dc)) || !wglMakeCurrent(gl_dc, gl_context)) fail("wglMakeCurrent", 0);
    printf(PREFIX "%s %s renderer %s\n", api_name, case_name, (const char *)glGetString(GL_RENDERER));
}

static void glsingle_present(uint32_t left, uint32_t right)
{
    opengl_draw(left, right);
    glFlush();
}

static DWORD WINAPI opengl_thread(void *hwnd)
{
    opengl_create(hwnd);
    opengl_present(RED, RED);
    return 0;
}

/* DirectDraw */

static IDirectDraw7 *ddraw;
static IDirectDrawSurface7 *primary;
static HWND ddraw_window;

static void ddraw_create(HWND hwnd)
{
    HRESULT (WINAPI *create)(GUID *, void **, REFIID, IUnknown *);
    DDSURFACEDESC2 desc = {.dwSize = sizeof(desc), .dwFlags = DDSD_CAPS, .ddsCaps = {DDSCAPS_PRIMARYSURFACE}};
    IDirectDrawClipper *clipper;

    create = (void *)GetProcAddress(LoadLibraryA("ddraw.dll"), "DirectDrawCreateEx");
    if (!create) fail("ddraw.dll", 0);
    check("DirectDrawCreateEx", create(NULL, (void **)&ddraw, &IID_IDirectDraw7, NULL));
    /* without a clipper the swapchain goes to the window of the cooperative level */
    check("SetCooperativeLevel", IDirectDraw7_SetCooperativeLevel(ddraw, which == RETURNED ? NULL : hwnd, DDSCL_NORMAL));
    check("CreateSurface", IDirectDraw7_CreateSurface(ddraw, &desc, &primary, NULL));
    check("CreateClipper", IDirectDraw7_CreateClipper(ddraw, 0, &clipper, NULL));
    check("SetHWnd", IDirectDrawClipper_SetHWnd(clipper, 0, hwnd));
    check("SetClipper", IDirectDrawSurface7_SetClipper(primary, clipper));
    IDirectDrawClipper_Release(clipper);
    ddraw_window = hwnd;
}

static void ddraw_present(uint32_t left, uint32_t right)
{
    DDBLTFX fx = {.dwSize = sizeof(fx), .dwFillColor = left & 0xffffff};
    RECT rect = {0, 0, WIDTH, HEIGHT};

    MapWindowPoints(ddraw_window, NULL, (POINT *)&rect, 2);
    check("Blt", IDirectDrawSurface7_Blt(primary, &rect, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
    if (left == right) return;
    rect.left += WIDTH / 2;
    fx.dwFillColor = right & 0xffffff;
    check("Blt", IDirectDrawSurface7_Blt(primary, &rect, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx));
}

static void ddraw_release(void)
{
    if (IDirectDrawSurface7_Release(primary)) fail("the primary surface stays", 0);
}

static void ddraw_again(void)
{
    IDirectDrawClipper *clipper;

    check("GetClipper", IDirectDrawSurface7_GetClipper(primary, &clipper));
    check("SetClipper", IDirectDrawSurface7_SetClipper(primary, NULL));
    check("SetClipper", IDirectDrawSurface7_SetClipper(primary, clipper));
    IDirectDrawClipper_Release(clipper);
}

static void ddraw_destroy(void)
{
    ddraw_release();
    IDirectDraw7_Release(ddraw);
}

/* Direct3D 9 */

static IDirect3DDevice9 *device9;
static IDirect3DSwapChain9 *swapchain9;

static void d3d9_create(HWND hwnd)
{
    D3DPRESENT_PARAMETERS params = {.BackBufferWidth = WIDTH, .BackBufferHeight = HEIGHT,
        .BackBufferFormat = D3DFMT_X8R8G8B8, .SwapEffect = D3DSWAPEFFECT_DISCARD, .Windowed = TRUE};
    IDirect3D9 *d3d9 = Direct3DCreate9(D3D_SDK_VERSION);

    if (!d3d9) fail("Direct3DCreate9", 0);
    params.hDeviceWindow = hwnd;
    /* the device keeps its own swapchain, so it gets another window */
    if (which == SWAPCHAIN) params.hDeviceWindow = CreateWindowA("clientview", "device", WS_POPUP, 0, 0, WIDTH, HEIGHT,
                                                                 NULL, NULL, NULL, NULL);
    check("CreateDevice", IDirect3D9_CreateDevice(d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, params.hDeviceWindow,
                                                  D3DCREATE_HARDWARE_VERTEXPROCESSING, &params, &device9));
    params.hDeviceWindow = hwnd;
    if (which == SWAPCHAIN) check("CreateAdditionalSwapChain",
                                  IDirect3DDevice9_CreateAdditionalSwapChain(device9, &params, &swapchain9));
    IDirect3D9_Release(d3d9);
}

static void d3d9_present(uint32_t left, uint32_t right)
{
    static const RECT half = {WIDTH / 2, 0, WIDTH, HEIGHT};
    IDirect3DSwapChain9 *swapchain = swapchain9;
    IDirect3DSurface9 *surface;

    if (!swapchain) check("GetSwapChain", IDirect3DDevice9_GetSwapChain(device9, 0, &swapchain));
    check("GetBackBuffer", IDirect3DSwapChain9_GetBackBuffer(swapchain, 0, D3DBACKBUFFER_TYPE_MONO, &surface));
    check("ColorFill", IDirect3DDevice9_ColorFill(device9, surface, NULL, left));
    check("ColorFill", IDirect3DDevice9_ColorFill(device9, surface, &half, right));
    IDirect3DSurface9_Release(surface);
    check("Present", IDirect3DSwapChain9_Present(swapchain, NULL, NULL, NULL, NULL, 0));
    if (swapchain != swapchain9) IDirect3DSwapChain9_Release(swapchain);
}

static void d3d9_release(void)
{
    if (IDirect3DSwapChain9_Release(swapchain9)) fail("the swapchain stays", 0);
}

/* The first double-buffered format with 8 bits per channel and no depth and stencil buffer, as
 * context_choose_pixel_format() in dlls/wined3d/context_gl.c chooses it. */
static void set_wined3d_format(HWND hwnd)
{
    static const DWORD flags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    PIXELFORMATDESCRIPTOR pfd;
    HDC hdc = GetDC(hwnd);
    int format = 0;

    do
        if (!DescribePixelFormat(hdc, ++format, sizeof(pfd), &pfd)) fail("no format as wined3d's", 0);
    while ((pfd.dwFlags & flags) != flags || pfd.iPixelType != PFD_TYPE_RGBA || pfd.cRedBits != 8 || pfd.cGreenBits != 8 ||
           pfd.cBlueBits != 8 || pfd.cAlphaBits != 8 || pfd.cDepthBits || pfd.cStencilBits);
    if (!SetPixelFormat(hdc, format, &pfd)) fail("SetPixelFormat", 0);
    ReleaseDC(hwnd, hdc);
    printf(PREFIX "%s %s format %d\n", api_name, case_name, format);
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

static void d3d11_release(void)
{
    ID3D11DeviceContext_ClearState(context11);
    if (IDXGISwapChain_Release(swapchain11)) fail("the swapchain stays", 0);
}

static void d3d11_destroy(void)
{
    d3d11_release();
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
    {"vulkan", VULKAN_CASES, vulkan_create, vulkan_present, vulkan_destroy},
    {"opengl", OPENGL_CASES, opengl_create, opengl_present, opengl_destroy},
    {"glsingle", 1u << FIRST | 1u << OVER | 1u << DESTROYED, glsingle_create, glsingle_present, opengl_destroy},
    {"ddraw", (WINED3D_CASES & ~(1u << IDLE)) | 1u << RETURNED, ddraw_create, ddraw_present, ddraw_destroy, ddraw_release,
     ddraw_again},
    {"d3d9", WINED3D_CASES | 1u << OWNFORMAT, d3d9_create, d3d9_present, d3d9_destroy, d3d9_release},
    {"d3d11", WINED3D_CASES, d3d11_create, d3d11_present, d3d11_destroy, d3d11_release},
    {"d3d12", COMMON_CASES, d3d12_create, d3d12_present, d3d12_destroy},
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

/* Bring the swapchain back to the window while the program holds every other DC that Wine has cached, so
 * that the swapchain gets a DC with the handle of the one that it gave back. */
static void return_swapchain(const struct api *api, HWND hwnd)
{
    HDC dcs[16];
    size_t i;

    for (i = 0; i < ARRAYSIZE(dcs); i++)
        if (!(dcs[i] = GetDCEx(hwnd, 0, DCX_CACHE | DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS))) fail("GetDCEx", 0);
    api->again();
    for (i = 0; i < ARRAYSIZE(dcs); i++) ReleaseDC(hwnd, dcs[i]);
}

int main(int argc, char **argv)
{
    static const char *cases[] = {"idle", "replaced", "reopened", "released", "child", "first", "over", "swapchain",
                                  "ownformat", "returned", "destroyed", "thread", "again", "retired", "covered",
                                  "device", "surface", "layered"};
    const struct api *api = NULL;
    WNDCLASSA wc = {0};
    HWND hwnd, child;
    HANDLE thread;
    BOOL frame;
    size_t i;

    for (i = 0; argc == 4 && i < ARRAYSIZE(apis); i++) if (!strcmp(argv[1], apis[i].name)) api = &apis[i];
    for (i = 0; argc == 4 && i < ARRAYSIZE(cases); i++) if (!strcmp(argv[2], cases[i])) which = i;
    if (!api || which < 0 || !(api->cases & 1u << which))
    {
        fprintf(stderr, "usage: clientview vulkan|opengl|d3d9|d3d11|d3d12 idle|first|destroyed <quit file>\n"
                        "       clientview opengl released|child|thread|covered <quit file>\n"
                        "       clientview glsingle first|over|destroyed <quit file>\n"
                        "       clientview ddraw first|over|swapchain|returned|destroyed <quit file>\n"
                        "       clientview d3d9 ownformat <quit file>\n"
                        "       clientview d3d9|d3d11 over|swapchain <quit file>\n"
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

    if (which == OWNFORMAT) set_wined3d_format(hwnd);
    if (which == THREAD)
    {
        if (!(thread = CreateThread(NULL, 0, opengl_thread, hwnd, 0, NULL))) fail("CreateThread", 0);
        while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) pump(1, NULL);
        CloseHandle(thread);
    }
    else api->create(hwnd);
    if (which == REPLACED || which == RETIRED)
    {
        api->present(RED, RED);
        create_vulkan_swapchain();
    }
    /* one color where the child goes: wincapture captures again while both halves have the same one */
    if (which == CHILD) api->present(GREEN, GREEN);
    else if (which != FIRST && which != THREAD) api->present(frame ? GREEN : RED, frame ? BLUE : RED);
    if (which == RETURNED)
    {
        return_swapchain(api, hwnd);
        api->present(RED, RED);
    }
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
    if (which == SWAPCHAIN) api->release();
    if (which == AGAIN) api->create(hwnd);
    if (which == RELEASED && !wglMakeCurrent(NULL, NULL)) fail("wglMakeCurrent", 0);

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
