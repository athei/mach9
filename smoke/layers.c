/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/surfaces.c under the bundled wine to check that the Metal layers of
 * closed windows and released swap chains are freed while the thread that
 * made them runs on:
 *
 *   layers opengl   opens a window, swaps one OpenGL frame, closes it. Before
 *                   that it draws once into a child window it has in a window
 *                   of another process, which it starts (layers host)
 *   layers d3d11    presents one frame through a Direct3D 11 device and swap
 *                   chain of its own on one window, and releases both
 *
 * It does that FIRST times and then MORE times, all on its main thread. After
 * each part it prints a line that ends with " count" and waits for a line on its
 * standard input, while surfaces counts the IOSurfaces the process has. A layer
 * that was not freed adds one.
 *
 * KosmicKrisp and DXMT each kept every layer, with a drawable of the window's
 * or the swap chain's size, until the thread ended: a thread of a Windows
 * program has neither the run loop that commits Core Animation's transactions
 * nor an autorelease pool. winemac.drv makes the layer for a window of another
 * process on that thread too, and left a transaction open, in which the later
 * layers stayed although KosmicKrisp committed its own changes.
 *
 * It prints "layers ok" and exits with 0, or with 1 when a call failed. */

#define COBJMACROS
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <d3d11.h>
#include <GL/gl.h>

#define PREFIX "wine-build smoke test: aarch64 "

#define HOST_TITLE "layers host"

#define FIRST 5
#define MORE 20

#define SIZE 256

/* Milliseconds the last frames and layers get to be freed */
#define SETTLE 1000

static void fail(const char *what, HRESULT hr)
{
    printf(PREFIX "layers failed: %s (%#lx, error %lu)\n", what, hr, GetLastError());
    fflush(stdout);
    ExitProcess(1);
}

static void pump(DWORD ms)
{
    LARGE_INTEGER start, now, freq;
    MSG msg;

    /* GetTickCount can be as old as the server's last update */
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    do
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
        Sleep(1);
        QueryPerformanceCounter(&now);
    } while ((now.QuadPart - start.QuadPart) * 1000 / freq.QuadPart < ms);
}

static HWND open_window(const char *title, HWND parent)
{
    HWND hwnd = CreateWindowExA(0, "layers", title, (parent ? WS_CHILD : WS_POPUP) | WS_VISIBLE, parent ? 0 : 100,
                                parent ? 0 : 100, SIZE, SIZE, parent, NULL, NULL, NULL);

    if (!hwnd) fail("CreateWindowEx", 0);
    return hwnd;
}

static void draw_opengl(HWND parent)
{
    PIXELFORMATDESCRIPTOR pfd = {0};
    HWND hwnd = open_window("layers", parent);
    HDC hdc = GetDC(hwnd);
    HGLRC context;

    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    if (!SetPixelFormat(hdc, ChoosePixelFormat(hdc, &pfd), &pfd)) fail("SetPixelFormat", 0);
    if (!(context = wglCreateContext(hdc))) fail("wglCreateContext", 0);
    if (!wglMakeCurrent(hdc, context)) fail("wglMakeCurrent", 0);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!SwapBuffers(hdc)) fail("SwapBuffers", 0);
    pump(5);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(context);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

/* The other process: shows a window until it gets a WM_CLOSE. */
static int host(void)
{
    HWND hwnd = open_window(HOST_TITLE, NULL);

    while (IsWindow(hwnd)) pump(10);
    return 0;
}

static void draw_in_other_process(void)
{
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    char path[MAX_PATH], command[MAX_PATH + 16];
    HWND hwnd = NULL;
    int i;

    GetModuleFileNameA(NULL, path, sizeof(path));
    snprintf(command, sizeof(command), "\"%s\" host", path);
    if (!CreateProcessA(path, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) fail("CreateProcess", 0);
    for (i = 0; i < 100 && !(hwnd = FindWindowA("layers", HOST_TITLE)); i++) pump(50);
    if (!hwnd) fail("no window of the other process", 0);
    draw_opengl(hwnd);
    PostMessageA(hwnd, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(pi.hProcess, 5000)) fail("the other process did not end", 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static void draw_d3d11(HWND hwnd)
{
    static const float green[4] = {0.0f, 1.0f, 0.0f, 1.0f};
    DXGI_SWAP_CHAIN_DESC desc = {0};
    ID3D11RenderTargetView *view;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *buffer;
    IDXGISwapChain *chain;
    ID3D11Device *device;
    HRESULT hr;

    desc.BufferDesc.Width = SIZE;
    desc.BufferDesc.Height = SIZE;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.OutputWindow = hwnd;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &desc,
                                       &chain, &device, NULL, &context);
    if (FAILED(hr)) fail("D3D11CreateDeviceAndSwapChain", hr);
    if (FAILED(hr = IDXGISwapChain_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&buffer))) fail("GetBuffer", hr);
    hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)buffer, NULL, &view);
    if (FAILED(hr)) fail("CreateRenderTargetView", hr);
    ID3D11Texture2D_Release(buffer);
    ID3D11DeviceContext_ClearRenderTargetView(context, view, green);
    if (FAILED(hr = IDXGISwapChain_Present(chain, 0, 0))) fail("Present", hr);
    pump(5);
    ID3D11DeviceContext_ClearState(context);
    ID3D11RenderTargetView_Release(view);
    IDXGISwapChain_Release(chain);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
}

static void count_layers(int count)
{
    char line[16];

    pump(SETTLE);
    printf(PREFIX "layers after %d count\n", count);
    fflush(stdout);
    if (!fgets(line, sizeof(line), stdin)) fail("no answer from surfaces", 0);
}

int main(int argc, char **argv)
{
    BOOL opengl = argc > 1 && !strcmp(argv[1], "opengl");
    HWND hwnd = NULL;
    WNDCLASSA wc = {0};
    int i;

    if (argc < 2 || (!opengl && strcmp(argv[1], "d3d11") && strcmp(argv[1], "host")))
    {
        fprintf(stderr, "usage: layers opengl|d3d11\n");
        return 2;
    }
    wc.lpfnWndProc = DefWindowProcA;
    wc.lpszClassName = "layers";
    if (!RegisterClassA(&wc)) fail("RegisterClass", 0);
    if (!strcmp(argv[1], "host")) return host();
    if (opengl) draw_in_other_process();
    else hwnd = open_window("layers", NULL);
    for (i = 1; i <= FIRST + MORE; i++)
    {
        if (opengl) draw_opengl(NULL);
        else draw_d3d11(hwnd);
        if (i == FIRST || i == FIRST + MORE) count_layers(i);
    }
    printf(PREFIX "layers ok\n");
    fflush(stdout);
    return 0;
}
