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

static void report(const char *what, long code)
{
    printf(PREFIX "other window failed: %s (0x%08lx)\n", what, code);
    fflush(stdout);
}

static void fail(const char *what, long code)
{
    report(what, code);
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

/* Start this program with the arguments, with the handles in its command
 * line inherited and its output going where this process's goes. */
static HANDLE start_self(const char *args)
{
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi;
    char path[MAX_PATH], cmdline[MAX_PATH + 128];

    GetModuleFileNameA(NULL, path, sizeof(path));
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

/* Wait for the object, handling the messages of this thread meanwhile. */
static void wait_pumping(HANDLE handle, DWORD timeout)
{
    DWORD start = GetTickCount();
    MSG msg;

    for (;;)
    {
        DWORD elapsed = GetTickCount() - start, ret;

        if (elapsed >= timeout) fail("timed out waiting", WAIT_TIMEOUT);
        ret = MsgWaitForMultipleObjects(1, &handle, FALSE, timeout - elapsed, QS_ALLINPUT);
        if (ret == WAIT_OBJECT_0) return;
        if (ret != WAIT_OBJECT_0 + 1) fail("MsgWaitForMultipleObjects", ret);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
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

int main(int argc, char **argv)
{
    char args[128];
    HANDLE ready, quit, child_process, render_process;
    HWND toplevel, child;
    DWORD code;
    int ok;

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
