/* The program bundle-wine.sh builds for x86_64 and i686 and runs under the
 * bundled wine to check that a process can render into the windows of
 * others, as the GPU process of Chromium, Electron, CEF and WebView2 does.
 *
 * Run without arguments, it creates a toplevel window, starts itself as a
 * second process (child) that creates a child window in that toplevel, and
 * then as a third process (render) that, on the default dxgi tree, creates a
 * Direct3D 11 swap chain on the toplevel and one on the child window and
 * presents each once, and creates a Vulkan instance and a Win32 surface on
 * the child window. Before winemac and DXMT drew into windows of another
 * process, DXMT's CreateSwapChain returned E_FAIL for both windows and
 * vkCreateWin32SurfaceKHR returned VK_ERROR_INCOMPATIBLE_DRIVER for the child.
 * The windows are never shown. The first process pumps messages while the
 * others run, since the renderer's processes ask it to show their layers.
 *
 * The renderer prints one line per check, runs all three and exits with 0
 * when they passed; the first process then prints "other window ok" and
 * exits with 0. A failed step prints why, and the program exits with 1.
 *
 * Run as "otherwindow.exe opengl <quit file>", it checks OpenGL into a child
 * window of another process, which win32u presents through the toplevel's
 * process. The first process shows a toplevel, the second creates two child
 * windows in it, side by side, and clears the left one to green with OpenGL
 * itself, and a third process clears the right one to blue. Once both have
 * swapped ten frames, the first process prints "opengl drawing" and goes on
 * until the quit file exists, which smoke/wincapture.c creates after it
 * captured the toplevel; the drawers draw until then. Before winemac showed
 * the views of such windows in the toplevel's process, Apple's OpenGL
 * (opengl=cgl) left both children blank. The drawers print the renderer, and
 * the first process prints "other window opengl ok" and exits with 0 when
 * all three processes ran through; the colors are wincapture's to check. A
 * step of the first process that fails stops the drawers before it exits.
 *
 * Run as "otherwindow.exe gdi <quit file> [drawer]", it checks GDI drawing
 * into a window of another process, as Chromium's software compositor does
 * it: its GPU process gets a DC of the browser's toplevel for each frame,
 * copies the frame with one BitBlt and releases the DC. The first process
 * shows a toplevel with a red background. Each time it asks for a frame, the
 * second copies green into the left half of the toplevel, below a strip it
 * leaves alone, and sets one pixel through a DC it never releases. From the
 * second frame on it also copies blue into a child window of its own, in a
 * container window of the first process that takes the right half. The first
 * process reads each frame back with GetPixel, where the strip must still be
 * red, and so does the second. The drawer is the program itself or, for one
 * of another arch, the exe in the third argument.
 *
 * A GetDC waits for the window's surface for a short time only, so a frame
 * can get lost while the first process does not handle messages. Then win32u
 * has to ask the toplevel to paint, and only then does the first process ask
 * for the frame again, as a compositor draws a frame only when something
 * changed: a frame that is lost without a WM_PAINT fails. Nothing else in
 * the test makes the toplevel paint while it waits for a frame. For the
 * first frame the first process does not handle messages for a second. The
 * second has no child window yet, since painting one would already ask for
 * the surface. Later the first process resizes the toplevel between frames,
 * and then while frames are drawn, after which one has to arrive.
 *
 * Two steps have the second process wait without handling messages, so that
 * nothing but its drawing calls can notice a change. In one the first
 * process moves the container, and the next frame has to follow the child.
 * In the other it resizes the toplevel, without a repaint, while the second
 * has a DC of it. What the second then draws through that DC is lost, for
 * which ReleaseDC has to ask the toplevel to paint.
 *
 * Then the toplevel gets per-pixel alpha, so that it has no surface to
 * share. The second process gets its DC a few times while the first does not
 * handle messages, which must not wait for an answer each time. Nor must it
 * for two windows of a thread that never handles any. After the toplevel is
 * an ordinary window again a last frame has to arrive. The first process
 * prints "gdi drawing", waits for the quit file as above, so that wincapture
 * can check what the screen shows, and prints "other window gdi ok". Before
 * win32u gave such a DC the window's surface, winemac dropped the drawing.
 *
 * Run as "otherwindow.exe parent <d3d11|opengl> <quit file>", it checks that
 * a window keeps showing what another process renders into it when SetParent
 * makes it a child, as a host program does that embeds a browser or a player.
 * The first process shows a toplevel and two popups. A second process clears
 * the left popup to green, and a third one a child window that it creates in
 * the right popup to blue, both with Direct3D 11 or both with OpenGL. Then the
 * first process moves the popups into the halves of the toplevel, waits for
 * more frames of both, prints "parent drawing" and goes on until the quit
 * file exists, as above. winemac hosted the layers of the renderers in the
 * popups' Cocoa windows only, so both halves went blank with the move, while
 * Present and SwapBuffers still succeeded. It prints "other window parent ok"
 * and exits with 0 when both renderers ran through.
 *
 * The few Vulkan declarations it needs are written out here, since
 * llvm-mingw has no Vulkan headers. Their layout is that of vulkan_core.h
 * and vulkan_win32.h. */

#define COBJMACROS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <GL/gl.h>

#if defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " "

/* VKAPI_PTR is __stdcall on 32-bit Windows, and nothing on 64-bit. */
#define VKAPI WINAPI

typedef struct VkInstance_T *VkInstance;
typedef uint64_t VkSurfaceKHR;
typedef int32_t VkResult;

typedef struct
{
    int32_t sType;
    const void *pNext;
    uint32_t flags;
    const void *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct
{
    int32_t sType;
    const void *pNext;
    uint32_t flags;
    HINSTANCE hinstance;
    HWND hwnd;
} VkWin32SurfaceCreateInfoKHR;

#define VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO 1
#define VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR 1000009000

typedef void (VKAPI *PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (VKAPI *PFN_vkGetInstanceProcAddr)(VkInstance, const char *);
typedef VkResult (VKAPI *PFN_vkCreateInstance)(const VkInstanceCreateInfo *, const void *, VkInstance *);
typedef void (VKAPI *PFN_vkDestroyInstance)(VkInstance, const void *);
typedef VkResult (VKAPI *PFN_vkCreateWin32SurfaceKHR)(VkInstance, const VkWin32SurfaceCreateInfoKHR *,
                                                      const void *, VkSurfaceKHR *);
typedef void (VKAPI *PFN_vkDestroySurfaceKHR)(VkInstance, VkSurfaceKHR, const void *);

static const char toplevel_class[] = "otherwindow_toplevel";
static const char child_class[] = "otherwindow_child";
/* the windows whose thread handles no messages */
static const char stuck_class[] = "otherwindow_stuck";

static void report(const char *what, long code)
{
    printf(PREFIX "other window failed: %s (0x%08lx)\n", what, code);
    fflush(stdout);
}

/* The event that stops the drawers of the opengl, gdi and parent cases, once the
 * first process started them: a failure sets it, so they end with it. */
static HANDLE drawers_quit;

static void fail(const char *what, long code)
{
    report(what, code);
    if (drawers_quit) SetEvent(drawers_quit);
    ExitProcess(1);
}

static void register_class(const char *name)
{
    WNDCLASSA wc = {0};

    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = name;
    if (!RegisterClassA(&wc)) fail("RegisterClass", GetLastError());
}

/* Start the exe with the arguments, with the handles in its command line
 * inherited and its output going where this process's goes. */
static HANDLE start_exe(const char *path, const char *args)
{
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi;
    char cmdline[MAX_PATH + 128];

    snprintf(cmdline, sizeof(cmdline), "\"%s\" %s", path, args);
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    SetHandleInformation(si.hStdOutput, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    SetHandleInformation(si.hStdError, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    fflush(stdout);
    if (!CreateProcessA(path, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        fail("CreateProcess", GetLastError());
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static HANDLE start_self(const char *args)
{
    char path[MAX_PATH];

    GetModuleFileNameA(NULL, path, sizeof(path));
    return start_exe(path, args);
}

static void pump_messages(void)
{
    MSG msg;

    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
}

/* Wait for the object, handling the messages of this thread meanwhile. */
static void wait_pumping(HANDLE handle, DWORD timeout)
{
    DWORD start = GetTickCount();

    for (;;)
    {
        DWORD elapsed = GetTickCount() - start, ret;

        if (elapsed >= timeout) fail("timed out waiting", WAIT_TIMEOUT);
        ret = MsgWaitForMultipleObjects(1, &handle, FALSE, timeout - elapsed, QS_ALLINPUT);
        if (ret == WAIT_OBJECT_0) return;
        if (ret != WAIT_OBJECT_0 + 1) fail("MsgWaitForMultipleObjects", ret);
        pump_messages();
    }
}

static HANDLE create_inherited_event(void)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE event;

    if (!(event = CreateEventA(&sa, TRUE, FALSE, NULL))) fail("CreateEvent", GetLastError());
    return event;
}

/* Each check of the renderer prints its result and returns whether it
 * passed, so that one run shows all of them. */
static int swap_chain(IDXGIFactory *factory, ID3D11Device *device, HWND hwnd, const char *what)
{
    DXGI_SWAP_CHAIN_DESC desc = {0};
    IDXGISwapChain *swapchain;
    HRESULT hr;

    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.OutputWindow = hwnd;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(hr = IDXGIFactory_CreateSwapChain(factory, (IUnknown *)device, &desc, &swapchain)))
    {
        report(what, hr);
        return 0;
    }
    hr = IDXGISwapChain_Present(swapchain, 0, 0);
    IDXGISwapChain_Release(swapchain);
    if (FAILED(hr))
    {
        report("Present", hr);
        return 0;
    }
    printf(PREFIX "d3d11 swap chain on %s ok\n", what);
    return 1;
}

static int render_d3d11(HWND toplevel, HWND child)
{
    ID3D11Device *device;
    IDXGIFactory *factory;
    HRESULT hr;
    int ok;

    if (FAILED(hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                      &device, NULL, NULL)))
        fail("D3D11CreateDevice", hr);
    if (FAILED(hr = CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory))) fail("CreateDXGIFactory", hr);
    ok = swap_chain(factory, device, toplevel, "another process's toplevel");
    ok = swap_chain(factory, device, child, "a child of another process in a toplevel of a third") && ok;
    IDXGIFactory_Release(factory);
    ID3D11Device_Release(device);
    return ok;
}

static int render_vulkan(HWND child)
{
    static const char *const extensions[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    VkInstanceCreateInfo create_info = {0};
    VkWin32SurfaceCreateInfoKHR surface_info = {0};
    PFN_vkGetInstanceProcAddr get_proc;
    PFN_vkCreateInstance create_instance;
    PFN_vkCreateWin32SurfaceKHR create_surface;
    PFN_vkDestroySurfaceKHR destroy_surface;
    PFN_vkDestroyInstance destroy_instance;
    VkInstance instance;
    VkSurfaceKHR surface;
    HMODULE vulkan;
    VkResult res;

    if (!(vulkan = LoadLibraryA("vulkan-1.dll"))) fail("LoadLibrary vulkan-1.dll", GetLastError());
    get_proc = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vulkan, "vkGetInstanceProcAddr");
    if (!get_proc) fail("vkGetInstanceProcAddr", 0);
    create_instance = (PFN_vkCreateInstance)get_proc(NULL, "vkCreateInstance");
    create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create_info.enabledExtensionCount = 2;
    create_info.ppEnabledExtensionNames = extensions;
    if ((res = create_instance(&create_info, NULL, &instance))) fail("vkCreateInstance", res);
    create_surface = (PFN_vkCreateWin32SurfaceKHR)get_proc(instance, "vkCreateWin32SurfaceKHR");
    destroy_surface = (PFN_vkDestroySurfaceKHR)get_proc(instance, "vkDestroySurfaceKHR");
    destroy_instance = (PFN_vkDestroyInstance)get_proc(instance, "vkDestroyInstance");
    surface_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    surface_info.hinstance = GetModuleHandleA(NULL);
    surface_info.hwnd = child;
    if ((res = create_surface(instance, &surface_info, NULL, &surface)))
    {
        report("vkCreateWin32SurfaceKHR on a child of another process in a toplevel of a third", res);
        destroy_instance(instance, NULL);
        return 0;
    }
    destroy_surface(instance, surface, NULL);
    destroy_instance(instance, NULL);
    printf(PREFIX "vulkan surface on a child of another process in a toplevel of a third ok\n");
    return 1;
}

/* Wait for the objects, all of them, handling the messages of this thread
 * meanwhile. */
static void wait_all_pumping(HANDLE *handles, DWORD count, DWORD timeout)
{
    DWORD i;

    for (i = 0; i < count; i++) wait_pumping(handles[i], timeout);
}

/* Clear the window to the color with OpenGL and swap until quit is set, and
 * set drawn after every tenth swap. */
static void draw_opengl(HWND hwnd, HANDLE quit, HANDLE drawn, const GLfloat color[3], const char *who)
{
    PIXELFORMATDESCRIPTOR pfd = {0};
    unsigned int frames = 0;
    int format;
    HGLRC context;
    HDC hdc;

    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    if (!(hdc = GetDC(hwnd))) fail("GetDC", GetLastError());
    if (!(format = ChoosePixelFormat(hdc, &pfd))) fail("ChoosePixelFormat", GetLastError());
    if (!SetPixelFormat(hdc, format, &pfd)) fail("SetPixelFormat", GetLastError());
    if (!(context = wglCreateContext(hdc))) fail("wglCreateContext", GetLastError());
    if (!wglMakeCurrent(hdc, context)) fail("wglMakeCurrent", GetLastError());
    printf(PREFIX "opengl renderer for %s: %s\n", who, (const char *)glGetString(GL_RENDERER));
    fflush(stdout);

    /* about 60 frames a second, until quit */
    while (MsgWaitForMultipleObjects(1, &quit, FALSE, 16, QS_ALLINPUT) != WAIT_OBJECT_0)
    {
        pump_messages();
        glClearColor(color[0], color[1], color[2], 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        if (!SwapBuffers(hdc)) fail("SwapBuffers", GetLastError());
        if (!(++frames % 10)) SetEvent(drawn);
    }
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(context);
    ReleaseDC(hwnd, hdc);
}

/* The same with Direct3D 11. */
static void draw_d3d11(HWND hwnd, HANDLE quit, HANDLE drawn, const float color[4])
{
    DXGI_SWAP_CHAIN_DESC desc = {0};
    ID3D11RenderTargetView *view;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *texture;
    IDXGISwapChain *swapchain;
    ID3D11Device *device;
    unsigned int frames = 0;
    HRESULT hr;

    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.OutputWindow = hwnd;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (FAILED(hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                                  &desc, &swapchain, &device, NULL, &context)))
        fail("D3D11CreateDeviceAndSwapChain", hr);
    if (FAILED(hr = IDXGISwapChain_GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void **)&texture)))
        fail("GetBuffer", hr);
    if (FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)texture, NULL, &view)))
        fail("CreateRenderTargetView", hr);
    ID3D11Texture2D_Release(texture);

    while (MsgWaitForMultipleObjects(1, &quit, FALSE, 16, QS_ALLINPUT) != WAIT_OBJECT_0)
    {
        pump_messages();
        ID3D11DeviceContext_ClearRenderTargetView(context, view, color);
        if (FAILED(hr = IDXGISwapChain_Present(swapchain, 0, 0))) fail("Present", hr);
        if (!(++frames % 10)) SetEvent(drawn);
    }
    ID3D11RenderTargetView_Release(view);
    IDXGISwapChain_Release(swapchain);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
}

/* Milliseconds the opengl, gdi and parent cases wait for each step, below the 30 s
 * bundle-wine.sh gives the run, so a step that stalls names itself. */
#define STEP_WAIT 10000

/* Handle messages until wincapture created the quit file. */
static void wait_quit_file(const char *quit_file)
{
    DWORD start = GetTickCount();

    while (GetFileAttributesA(quit_file) == INVALID_FILE_ATTRIBUTES)
    {
        if (GetTickCount() - start >= STEP_WAIT) fail("timed out waiting for the quit file", WAIT_TIMEOUT);
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        pump_messages();
    }
}

/* The opengl case of the first process, see the header. */
static int run_opengl(const char *quit_file)
{
    char args[160];
    HANDLE ready, quit, drawn[2], child_process, render_process, processes[2];
    HWND toplevel, right;
    DWORD code;

    register_class(toplevel_class);
    if (!(toplevel = CreateWindowExA(0, toplevel_class, "otherwindow opengl", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                     100, 100, 400, 300, NULL, NULL, GetModuleHandleA(NULL), NULL)))
        fail("CreateWindowEx of the toplevel", GetLastError());

    ready = create_inherited_event();
    quit = drawers_quit = create_inherited_event();
    drawn[0] = create_inherited_event();
    drawn[1] = create_inherited_event();
    snprintf(args, sizeof(args), "glchild %#lx %#lx %#lx %#lx", (unsigned long)(UINT_PTR)toplevel,
             (unsigned long)(UINT_PTR)ready, (unsigned long)(UINT_PTR)quit, (unsigned long)(UINT_PTR)drawn[0]);
    child_process = start_self(args);
    wait_pumping(ready, STEP_WAIT);
    /* the second process draws into the left child itself */
    if (!(right = GetDlgItem(toplevel, 2))) fail("GetDlgItem of the right child", GetLastError());

    snprintf(args, sizeof(args), "glrender %#lx %#lx %#lx", (unsigned long)(UINT_PTR)right,
             (unsigned long)(UINT_PTR)quit, (unsigned long)(UINT_PTR)drawn[1]);
    render_process = start_self(args);
    wait_all_pumping(drawn, 2, STEP_WAIT);
    printf(PREFIX "opengl drawing\n");
    fflush(stdout);

    wait_quit_file(quit_file);
    SetEvent(quit);
    processes[0] = render_process;
    processes[1] = child_process;
    wait_all_pumping(processes, 2, STEP_WAIT);
    GetExitCodeProcess(render_process, &code);
    if (code) fail("the renderer", code);
    GetExitCodeProcess(child_process, &code);
    if (code) fail("the child's process", code);
    printf(PREFIX "other window opengl ok\n");
    return 0;
}

/* A renderer of the parent case: draw into the popup, or into a child window
 * of this process that covers it. */
static int draw_popup(const char *api, BOOL own_child, HWND hwnd, HANDLE quit, HANDLE drawn)
{
    static const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f}, blue[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    const float *color = own_child ? blue : green;
    RECT rect;

    if (own_child)
    {
        register_class(child_class);
        if (!GetClientRect(hwnd, &rect)) fail("GetClientRect of the popup", GetLastError());
        if (!(hwnd = CreateWindowExA(WS_EX_NOPARENTNOTIFY, child_class, NULL, WS_CHILD | WS_VISIBLE, 0, 0,
                                     rect.right, rect.bottom, hwnd, NULL, GetModuleHandleA(NULL), NULL)))
            fail("CreateWindowEx of the child", GetLastError());
    }
    if (!strcmp(api, "d3d11")) draw_d3d11(hwnd, quit, drawn, color);
    else draw_opengl(hwnd, quit, drawn, color, own_child ? "its child of another process's popup"
                                                         : "another process's popup");
    return 0;
}

/* The parent case of the first process, see the header. */
static int run_parent(const char *api, const char *quit_file)
{
    HANDLE quit, drawn[2], processes[2];
    HWND toplevel, popups[2];
    char args[160];
    DWORD code, start;
    RECT rect;
    int i;

    register_class(toplevel_class);
    if (!(toplevel = CreateWindowExA(0, toplevel_class, "otherwindow parent",
                                     WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN, 100, 100, 400, 300, NULL,
                                     NULL, GetModuleHandleA(NULL), NULL)))
        fail("CreateWindowEx of the toplevel", GetLastError());
    if (!GetClientRect(toplevel, &rect)) fail("GetClientRect of the toplevel", GetLastError());

    quit = drawers_quit = create_inherited_event();
    for (i = 0; i < 2; i++)
    {
        if (!(popups[i] = CreateWindowExA(0, toplevel_class, NULL, WS_POPUP | WS_VISIBLE, 550 + i * 250, 100,
                                          rect.right / 2, rect.bottom, NULL, NULL, GetModuleHandleA(NULL), NULL)))
            fail("CreateWindowEx of a popup", GetLastError());
        drawn[i] = create_inherited_event();
        snprintf(args, sizeof(args), "popup %s %d %#lx %#lx %#lx", api, i, (unsigned long)(UINT_PTR)popups[i],
                 (unsigned long)(UINT_PTR)quit, (unsigned long)(UINT_PTR)drawn[i]);
        processes[i] = start_self(args);
    }
    wait_all_pumping(drawn, 2, STEP_WAIT);

    for (i = 0; i < 2; i++)
    {
        SetWindowLongA(popups[i], GWL_STYLE, WS_CHILD | WS_VISIBLE);
        if (!SetParent(popups[i], toplevel)) fail("SetParent", GetLastError());
        if (!SetWindowPos(popups[i], NULL, i * (rect.right / 2), 0, rect.right / 2, rect.bottom, SWP_NOZORDER))
            fail("SetWindowPos", GetLastError());
    }
    pump_messages();
    for (i = 0; i < 2; i++) ResetEvent(drawn[i]);
    wait_all_pumping(drawn, 2, STEP_WAIT);
    /* the frames have to reach the screen, and wincapture takes the first
     * capture with two colors */
    for (start = GetTickCount(); GetTickCount() - start < 500;)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        pump_messages();
    }
    printf(PREFIX "parent drawing\n");
    fflush(stdout);

    wait_quit_file(quit_file);
    SetEvent(quit);
    wait_all_pumping(processes, 2, STEP_WAIT);
    for (i = 0; i < 2; i++)
    {
        GetExitCodeProcess(processes[i], &code);
        if (code) fail("a renderer", code);
    }
    printf(PREFIX "other window parent ok\n");
    return 0;
}

/* The height of the strip of the toplevel that only the first process of the
 * gdi case paints, and its color. */
#define STRIP_HEIGHT 40
#define STRIP_COLOR RGB(255, 0, 0)

/* The colors of a frame of the gdi case. One channel tells a frame from those
 * before it. */
#define LEFT_COLOR(frame) RGB((frame) % 16, 255, 0)
#define RIGHT_COLOR(frame) RGB((frame) % 16, 0, 255)
#define MARK_COLOR(frame) RGB(0, 255, (frame) % 16)
#define MARK_POS 8, STRIP_HEIGHT + 8

/* Fill the rect of the window as a software compositor presents a frame. */
static void blit_frame(HWND hwnd, int x, int y, int width, int height, COLORREF color)
{
    BITMAPINFO info = {{0}};
    DWORD *bits;
    HBITMAP bitmap;
    HDC hdc, mem;
    int i;

    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    mem = CreateCompatibleDC(NULL);
    if (!(bitmap = CreateDIBSection(mem, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0)))
        fail("CreateDIBSection", GetLastError());
    SelectObject(mem, bitmap);
    for (i = 0; i < width * height; i++)
        bits[i] = GetRValue(color) << 16 | GetGValue(color) << 8 | GetBValue(color);
    if (!(hdc = GetDC(hwnd))) fail("GetDC", GetLastError());
    if (!BitBlt(hdc, x, y, width, height, mem, 0, 0, SRCCOPY)) fail("BitBlt", GetLastError());
    ReleaseDC(hwnd, hdc);
    DeleteDC(mem);
    DeleteObject(bitmap);
}

static COLORREF window_pixel(HWND hwnd, int x, int y)
{
    HDC hdc = GetDC(hwnd);
    COLORREF color = GetPixel(hdc, x, y);

    ReleaseDC(hwnd, hdc);
    return color;
}

/* What the second process does the next time draw is set, which the first
 * leaves in a property of the toplevel. */
static const char step_prop[] = "otherwindow step";
enum step
{
    STEP_FRAME,    /* draw a frame */
    STEP_CHILD,    /* create the child window in the container */
    STEP_RESIZING, /* draw a frame while the toplevel is resized */
    STEP_QUIET,    /* handle no messages until the next step */
    STEP_HOLD,     /* the same, and get a DC of the toplevel */
    STEP_RELEASE,  /* the same, and draw through that DC and release it */
    STEP_LISTEN,   /* handle messages again */
    STEP_REFUSED,  /* get DCs of the toplevel, which shares no surface */
    STEP_STUCK,    /* get DCs of the windows whose thread handles no messages */
};

static void check_dc_time(DWORD start, DWORD limit, const char *what)
{
    DWORD elapsed = GetTickCount() - start;

    if (elapsed >= limit) fail(what, elapsed);
}

/* Get the DC of a toplevel that shares no surface, while its process does not
 * handle messages. Each wait takes 100 ms. */
static void check_refused_dc(HWND toplevel)
{
    DWORD start = GetTickCount();
    int i;

    for (i = 0; i < 10; i++) ReleaseDC(toplevel, GetDC(toplevel));
    check_dc_time(start, 500, "milliseconds for 10 GetDC of a toplevel that refused");
}

/* Get the DCs of the two stuck windows in turn: each may wait once. */
static void check_stuck_dc(void)
{
    HWND first = FindWindowA(stuck_class, NULL), second = FindWindowExA(NULL, first, stuck_class, NULL);
    DWORD start = GetTickCount();
    int i;

    if (!first || !second) fail("FindWindow of the stuck windows", GetLastError());
    for (i = 0; i < 10; i++)
    {
        ReleaseDC(first, GetDC(first));
        ReleaseDC(second, GetDC(second));
    }
    check_dc_time(start, 1000, "milliseconds for 10 GetDC of each of two stuck windows");
}

/* Draw a frame, and a pixel of it through the DC that is held. */
static void draw_gdi_frame(HWND toplevel, HWND child, HDC held, unsigned int frame, BOOL resizing)
{
    COLORREF strip;
    RECT rect;
    int half;

    if (!GetClientRect(toplevel, &rect)) fail("GetClientRect of the toplevel", GetLastError());
    half = rect.right / 2;
    blit_frame(toplevel, 0, STRIP_HEIGHT, half, rect.bottom - STRIP_HEIGHT, LEFT_COLOR(frame));
    if (child) blit_frame(child, 0, 0, rect.right - half, rect.bottom - STRIP_HEIGHT, RIGHT_COLOR(frame));
    SetPixel(held, MARK_POS, MARK_COLOR(frame));
    strip = window_pixel(toplevel, half, STRIP_HEIGHT / 2);
    /* no color in a lost frame, which the first process finds out itself, and
     * any color before it painted what a resize exposed */
    if (strip != STRIP_COLOR && strip != CLR_INVALID && !resizing)
        fail("the strip as the drawer reads it", strip);
}

static HWND create_child(HWND toplevel)
{
    HWND child = CreateWindowExA(WS_EX_NOPARENTNOTIFY, child_class, NULL, WS_CHILD | WS_VISIBLE, 0, 0, 1, 1,
                                 GetWindow(toplevel, GW_CHILD), NULL, GetModuleHandleA(NULL), NULL);

    if (!child) fail("CreateWindowEx of the child", GetLastError());
    return child;
}

/* The second process of the gdi case: do a step each time draw is set. */
static int draw_gdi(HWND toplevel, HANDLE quit, HANDLE draw, HANDLE drawn)
{
    HANDLE handles[2] = {quit, draw};
    unsigned int frame = 0;
    HDC held = NULL, hdc = NULL;
    HWND child = NULL;
    BOOL quiet = FALSE;
    DWORD ret;

    drawers_quit = quit;
    register_class(child_class);
    SetEvent(drawn);
    for (;;)
    {
        enum step step;

        if (quiet) ret = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        else ret = MsgWaitForMultipleObjects(2, handles, FALSE, INFINITE, QS_ALLINPUT);
        if (ret == WAIT_OBJECT_0) return 0;
        if (!quiet) pump_messages();
        if (ret != WAIT_OBJECT_0 + 1) continue;
        ResetEvent(draw);
        step = (enum step)(UINT_PTR)GetPropA(toplevel, step_prop);
        quiet = step == STEP_QUIET || step == STEP_HOLD || step == STEP_RELEASE;
        switch (step)
        {
        case STEP_FRAME:
        case STEP_RESIZING:
            if (!held && !(held = GetDC(toplevel))) fail("GetDC", GetLastError());
            draw_gdi_frame(toplevel, child, held, ++frame, step == STEP_RESIZING);
            break;
        case STEP_CHILD:
            child = create_child(toplevel);
            break;
        case STEP_QUIET:
        case STEP_LISTEN:
            break;
        case STEP_HOLD:
            if (!(hdc = GetDC(toplevel))) fail("GetDC", GetLastError());
            break;
        case STEP_RELEASE:
            if (!PatBlt(hdc, 0, STRIP_HEIGHT, 100, 100, WHITENESS)) fail("PatBlt", GetLastError());
            ReleaseDC(toplevel, hdc);
            break;
        case STEP_REFUSED:
            check_refused_dc(toplevel);
            break;
        case STEP_STUCK:
            check_stuck_dc();
            break;
        }
        SetEvent(drawn);
    }
}

static BOOL check_pixel(HWND toplevel, int x, int y, COLORREF expect, unsigned int frame, const char *what)
{
    COLORREF color = window_pixel(toplevel, x, y);

    if (color == expect) return TRUE;
    printf(PREFIX "gdi frame %u: %s at %d,%d is 0x%06lx, not 0x%06lx\n", frame, what, x, y, color, expect);
    return FALSE;
}

static BOOL check_frame(HWND toplevel, unsigned int frame)
{
    HWND container = GetWindow(toplevel, GW_CHILD);
    RECT rect, child;

    GetClientRect(toplevel, &rect);
    GetWindowRect(container, &child);
    MapWindowPoints(NULL, toplevel, (POINT *)&child, 2);
    return check_pixel(toplevel, rect.right / 4, STRIP_HEIGHT / 2, STRIP_COLOR, frame, "the strip") &&
           check_pixel(toplevel, rect.right / 4, rect.bottom - 10, LEFT_COLOR(frame), frame, "the left half") &&
           (!container ||
            (check_pixel(toplevel, child.left + 4, child.bottom - 10, RIGHT_COLOR(frame), frame, "the child") &&
             check_pixel(toplevel, child.right - 4, child.bottom - 10, RIGHT_COLOR(frame), frame, "the child"))) &&
           check_pixel(toplevel, MARK_POS, MARK_COLOR(frame), frame, "the pixel set through the held DC");
}

/* the WM_PAINTs of the toplevel, and the frames asked for */
static unsigned int paints, frames;

static LRESULT CALLBACK gdi_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_PAINT && !(GetWindowLongA(hwnd, GWL_STYLE) & WS_CHILD)) paints++;
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static void set_step(HWND toplevel, enum step step)
{
    if (!SetPropA(toplevel, step_prop, (HANDLE)(UINT_PTR)step)) fail("SetProp", GetLastError());
}

/* Set draw and wait for drawn, after not handling messages for some
 * milliseconds. */
static void request_drawing(HANDLE draw, HANDLE drawn, DWORD busy)
{
    SetEvent(draw);
    Sleep(busy);
    wait_pumping(drawn, STEP_WAIT);
    ResetEvent(drawn);
    pump_messages();
}

/* Have the drawer draw a frame, and again while the frame got lost and the
 * toplevel was asked to paint. */
static void draw_frame(HWND toplevel, HANDLE draw, HANDLE drawn, DWORD busy)
{
    int tries;

    for (tries = 0; tries < 20; tries++, busy = 0)
    {
        paints = 0;
        request_drawing(draw, drawn, busy);
        if (check_frame(toplevel, ++frames)) return;
        if (!paints) fail("a frame was lost without a WM_PAINT", frames);
        printf(PREFIX "gdi frame %u was lost, the toplevel was asked to paint\n", frames);
    }
    fail("no frame arrived", frames);
}

/* Resize the toplevel while the drawer draws a frame. The resize makes it paint
 * as well, so only the next frame tells whether the drawing goes on. */
static void resize_during_frame(HWND toplevel, HANDLE draw, HANDLE drawn, int width, int height)
{
    frames++;
    SetEvent(draw);
    SetWindowPos(toplevel, NULL, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    wait_pumping(drawn, STEP_WAIT);
    ResetEvent(drawn);
    pump_messages();
}

/* Have the drawer do a step that draws no frame. */
static void run_step(HWND toplevel, HANDLE draw, HANDLE drawn, enum step step, DWORD busy)
{
    set_step(toplevel, step);
    request_drawing(draw, drawn, busy);
    set_step(toplevel, STEP_FRAME);
}

static void paint_toplevel(HWND toplevel)
{
    pump_messages();
    RedrawWindow(toplevel, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    pump_messages();
}

/* Set the size of the toplevel and have everything painted and the child of
 * the drawer in its right half, so that no WM_PAINT is left to come. */
static void place_windows(HWND toplevel, int width, int height)
{
    HWND container = GetWindow(toplevel, GW_CHILD), child = GetWindow(container, GW_CHILD);
    RECT rect;

    pump_messages();
    SetWindowPos(toplevel, NULL, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    GetClientRect(toplevel, &rect);
    if (container && !SetWindowPos(container, NULL, rect.right / 2, STRIP_HEIGHT, rect.right - rect.right / 2,
                                   rect.bottom - STRIP_HEIGHT, SWP_NOZORDER | SWP_NOACTIVATE))
        fail("SetWindowPos of the container", GetLastError());
    if (child && !SetWindowPos(child, NULL, 0, 0, rect.right - rect.right / 2, rect.bottom - STRIP_HEIGHT,
                               SWP_NOZORDER | SWP_NOACTIVATE))
        fail("SetWindowPos of the child", GetLastError());
    paint_toplevel(toplevel);
}

/* Move the container 50 pixels to the left, which the drawer does not notice. */
static void check_moved_container(HWND toplevel, HANDLE draw, HANDLE drawn)
{
    HWND container = GetWindow(toplevel, GW_CHILD);
    RECT rect;

    run_step(toplevel, draw, drawn, STEP_QUIET, 0);
    GetClientRect(toplevel, &rect);
    if (!SetWindowPos(container, NULL, rect.right / 2 - 50, STRIP_HEIGHT, 0, 0,
                      SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
        fail("SetWindowPos of the container", GetLastError());
    paint_toplevel(toplevel);
    draw_frame(toplevel, draw, drawn, 0);
}

/* Resize the toplevel past the size its surface is rounded to while the drawer
 * has a DC of it. */
static void check_lost_release(HWND toplevel, HANDLE draw, HANDLE drawn)
{
    DWORD start;

    run_step(toplevel, draw, drawn, STEP_HOLD, 0);
    SetWindowPos(toplevel, NULL, 0, 0, 640, 480, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW);
    pump_messages();
    paints = 0;
    run_step(toplevel, draw, drawn, STEP_RELEASE, 0);
    for (start = GetTickCount(); !paints && GetTickCount() - start < 2000;)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        pump_messages();
    }
    if (!paints) fail("a drawing was lost in ReleaseDC without a WM_PAINT", 0);
    run_step(toplevel, draw, drawn, STEP_LISTEN, 0);
}

/* Create two toplevels and handle no messages until quit is set. */
static DWORD WINAPI stuck_thread(void *arg)
{
    HANDLE *events = arg;
    HWND windows[2];
    int i;

    for (i = 0; i < 2; i++)
        if (!(windows[i] = CreateWindowExA(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, stuck_class, NULL,
                                           WS_POPUP | WS_VISIBLE, i * 120, 50, 100, 40, NULL, NULL,
                                           GetModuleHandleA(NULL), NULL)))
            fail("CreateWindowEx of a stuck window", GetLastError());
    SetEvent(events[0]);
    WaitForSingleObject(events[1], INFINITE);
    for (i = 0; i < 2; i++) DestroyWindow(windows[i]);
    return 0;
}

static void check_stuck_windows(HWND toplevel, HANDLE draw, HANDLE drawn)
{
    HANDLE events[2] = {CreateEventA(NULL, TRUE, FALSE, NULL), CreateEventA(NULL, TRUE, FALSE, NULL)}, thread;

    register_class(stuck_class);
    if (!(thread = CreateThread(NULL, 0, stuck_thread, events, 0, NULL))) fail("CreateThread", GetLastError());
    wait_pumping(events[0], STEP_WAIT);
    run_step(toplevel, draw, drawn, STEP_STUCK, 0);
    SetEvent(events[1]);
    wait_pumping(thread, STEP_WAIT);
}

/* Give the toplevel per-pixel alpha, with which it has no surface to share. */
static void make_layered(HWND toplevel)
{
    BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    BITMAPINFO info = {{0}};
    HDC mem = CreateCompatibleDC(NULL);
    POINT origin = {0, 0};
    HBITMAP bitmap;
    DWORD *bits;
    RECT rect;
    SIZE size;
    int i;

    GetWindowRect(toplevel, &rect);
    size.cx = rect.right - rect.left;
    size.cy = rect.bottom - rect.top;
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size.cx;
    info.bmiHeader.biHeight = -size.cy;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    if (!(bitmap = CreateDIBSection(mem, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0)))
        fail("CreateDIBSection", GetLastError());
    for (i = 0; i < size.cx * size.cy; i++) bits[i] = 0x80800000;
    SelectObject(mem, bitmap);
    SetWindowLongA(toplevel, GWL_EXSTYLE, GetWindowLongA(toplevel, GWL_EXSTYLE) | WS_EX_LAYERED);
    if (!UpdateLayeredWindow(toplevel, NULL, NULL, &size, mem, &origin, 0, &blend, ULW_ALPHA))
        fail("UpdateLayeredWindow", GetLastError());
    DeleteDC(mem);
    DeleteObject(bitmap);
    pump_messages();
}

/* The gdi case of the first process, see the header. */
static int run_gdi(const char *quit_file, const char *drawer)
{
    char args[160];
    HANDLE quit, draw, drawn, draw_process;
    WNDCLASSA wc = {0};
    HWND toplevel;
    DWORD code, start;
    int i;

    wc.lpfnWndProc = gdi_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = toplevel_class;
    wc.hbrBackground = CreateSolidBrush(STRIP_COLOR);
    if (!RegisterClassA(&wc)) fail("RegisterClass", GetLastError());
    if (!(toplevel = CreateWindowExA(0, toplevel_class, "otherwindow gdi", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                     100, 100, 400, 300, NULL, NULL, GetModuleHandleA(NULL), NULL)))
        fail("CreateWindowEx of the toplevel", GetLastError());
    UpdateWindow(toplevel);
    pump_messages();

    quit = drawers_quit = create_inherited_event();
    draw = create_inherited_event();
    drawn = create_inherited_event();
    snprintf(args, sizeof(args), "gdidraw %#lx %#lx %#lx %#lx", (unsigned long)(UINT_PTR)toplevel,
             (unsigned long)(UINT_PTR)quit, (unsigned long)(UINT_PTR)draw, (unsigned long)(UINT_PTR)drawn);
    draw_process = drawer ? start_exe(drawer, args) : start_self(args);

    wait_pumping(drawn, STEP_WAIT);
    ResetEvent(drawn);

    place_windows(toplevel, 400, 300);
    draw_frame(toplevel, draw, drawn, 1000);
    if (!CreateWindowExA(0, toplevel_class, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 1, 1,
                         toplevel, NULL, GetModuleHandleA(NULL), NULL))
        fail("CreateWindowEx of the container", GetLastError());
    run_step(toplevel, draw, drawn, STEP_CHILD, 0);
    place_windows(toplevel, 400, 300);
    for (i = 0; i < 4; i++) draw_frame(toplevel, draw, drawn, 0);
    check_moved_container(toplevel, draw, drawn);
    check_lost_release(toplevel, draw, drawn);
    place_windows(toplevel, 640, 480);
    for (i = 0; i < 4; i++) draw_frame(toplevel, draw, drawn, 0);
    set_step(toplevel, STEP_RESIZING);
    for (i = 0; i < 20; i++) resize_during_frame(toplevel, draw, drawn, 400 + i % 4 * 150, 300 + i % 3 * 150);
    set_step(toplevel, STEP_FRAME);
    place_windows(toplevel, 800, 620);
    draw_frame(toplevel, draw, drawn, 0);

    make_layered(toplevel);
    run_step(toplevel, draw, drawn, STEP_REFUSED, 1000);
    check_stuck_windows(toplevel, draw, drawn);
    SetWindowLongA(toplevel, GWL_EXSTYLE, GetWindowLongA(toplevel, GWL_EXSTYLE) & ~WS_EX_LAYERED);
    place_windows(toplevel, 800, 620);
    draw_frame(toplevel, draw, drawn, 0);

    /* the last frame has to reach the screen without another one after it */
    for (start = GetTickCount(); GetTickCount() - start < 300;)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        pump_messages();
    }
    printf(PREFIX "gdi drawing\n");
    fflush(stdout);
    wait_quit_file(quit_file);
    SetEvent(quit);
    wait_pumping(draw_process, STEP_WAIT);
    GetExitCodeProcess(draw_process, &code);
    if (code) fail("the drawer", code);
    printf(PREFIX "other window gdi ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    static const GLfloat green[3] = {0.0f, 1.0f, 0.0f}, blue[3] = {0.0f, 0.0f, 1.0f};
    char args[128];
    HANDLE ready, quit, child_process, render_process;
    HWND toplevel, child;
    DWORD code;
    int ok;

    if (argc == 3 && !strcmp(argv[1], "opengl")) return run_opengl(argv[2]);
    if ((argc == 3 || argc == 4) && !strcmp(argv[1], "gdi")) return run_gdi(argv[2], argc == 4 ? argv[3] : NULL);
    if (argc == 4 && !strcmp(argv[1], "parent")) return run_parent(argv[2], argv[3]);
    if (argc == 7 && !strcmp(argv[1], "popup"))
        return draw_popup(argv[2], atoi(argv[3]), (HWND)(UINT_PTR)strtoull(argv[4], NULL, 0),
                          (HANDLE)(UINT_PTR)strtoull(argv[5], NULL, 0), (HANDLE)(UINT_PTR)strtoull(argv[6], NULL, 0));
    if (argc == 6 && !strcmp(argv[1], "gdidraw"))
        return draw_gdi((HWND)(UINT_PTR)strtoull(argv[2], NULL, 0), (HANDLE)(UINT_PTR)strtoull(argv[3], NULL, 0),
                        (HANDLE)(UINT_PTR)strtoull(argv[4], NULL, 0), (HANDLE)(UINT_PTR)strtoull(argv[5], NULL, 0));
    if (argc == 6 && !strcmp(argv[1], "glchild"))
    {
        HWND left;
        RECT rect;

        toplevel = (HWND)(UINT_PTR)strtoull(argv[2], NULL, 0);
        register_class(child_class);
        if (!GetClientRect(toplevel, &rect)) fail("GetClientRect of the toplevel", GetLastError());
        if (!(left = CreateWindowExA(WS_EX_NOPARENTNOTIFY, child_class, NULL, WS_CHILD | WS_VISIBLE, 0, 0,
                                     rect.right / 2, rect.bottom, toplevel, (HMENU)1, GetModuleHandleA(NULL), NULL)))
            fail("CreateWindowEx of the left child", GetLastError());
        if (!CreateWindowExA(WS_EX_NOPARENTNOTIFY, child_class, NULL, WS_CHILD | WS_VISIBLE, rect.right / 2, 0,
                             rect.right - rect.right / 2, rect.bottom, toplevel, (HMENU)2, GetModuleHandleA(NULL), NULL))
            fail("CreateWindowEx of the right child", GetLastError());
        SetEvent((HANDLE)(UINT_PTR)strtoull(argv[3], NULL, 0));
        draw_opengl(left, (HANDLE)(UINT_PTR)strtoull(argv[4], NULL, 0), (HANDLE)(UINT_PTR)strtoull(argv[5], NULL, 0),
                    green, "a child of another process's toplevel");
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "glrender"))
    {
        draw_opengl((HWND)(UINT_PTR)strtoull(argv[2], NULL, 0), (HANDLE)(UINT_PTR)strtoull(argv[3], NULL, 0),
                    (HANDLE)(UINT_PTR)strtoull(argv[4], NULL, 0), blue,
                    "a child of another process in a toplevel of a third");
        return 0;
    }

    if (argc == 5 && !strcmp(argv[1], "child"))
    {
        toplevel = (HWND)(UINT_PTR)strtoull(argv[2], NULL, 0);
        register_class(child_class);
        if (!CreateWindowExA(WS_EX_NOPARENTNOTIFY, child_class, NULL, WS_CHILD | WS_VISIBLE, 10, 10, 100, 80,
                             toplevel, NULL, GetModuleHandleA(NULL), NULL))
            fail("CreateWindowEx of the child", GetLastError());
        SetEvent((HANDLE)(UINT_PTR)strtoull(argv[3], NULL, 0));
        wait_pumping((HANDLE)(UINT_PTR)strtoull(argv[4], NULL, 0), 60000);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "render"))
    {
        toplevel = (HWND)(UINT_PTR)strtoull(argv[2], NULL, 0);
        child = (HWND)(UINT_PTR)strtoull(argv[3], NULL, 0);
        ok = render_d3d11(toplevel, child);
        ok = render_vulkan(child) && ok;
        fflush(stdout);
        return ok ? 0 : 1;
    }

    register_class(toplevel_class);
    if (!(toplevel = CreateWindowExA(0, toplevel_class, NULL, WS_OVERLAPPEDWINDOW, 100, 100, 300, 200, NULL,
                                     NULL, GetModuleHandleA(NULL), NULL)))
        fail("CreateWindowEx of the toplevel", GetLastError());

    ready = create_inherited_event();
    quit = create_inherited_event();
    snprintf(args, sizeof(args), "child %#lx %#lx %#lx", (unsigned long)(UINT_PTR)toplevel,
             (unsigned long)(UINT_PTR)ready, (unsigned long)(UINT_PTR)quit);
    child_process = start_self(args);
    wait_pumping(ready, 30000);
    if (!(child = FindWindowExA(toplevel, NULL, child_class, NULL))) fail("FindWindowEx of the child", 0);

    snprintf(args, sizeof(args), "render %#lx %#lx", (unsigned long)(UINT_PTR)toplevel,
             (unsigned long)(UINT_PTR)child);
    render_process = start_self(args);
    wait_pumping(render_process, 60000);
    GetExitCodeProcess(render_process, &code);
    SetEvent(quit);
    wait_pumping(child_process, 30000);
    if (code) fail("the renderer", code);

    printf(PREFIX "other window ok\n");
    return 0;
}
