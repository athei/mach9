/* The Direct3D device program bundle-wine.sh builds for i686, x86_64 and
 * aarch64 and runs under the bundled wine, once per Direct3D implementation
 * and renderer a compatdb rule can choose (check_d3d_devices). The mode, its
 * first argument, picks the API:
 *
 *   d3d8      Direct3D 8, i686 only: Wine builds no 64-bit d3d8.dll
 *             ("configure: Disable d3d8.dll on 64-bit targets.").
 *   d3d9      Direct3D 9.
 *   d3d10     D3D10CreateDevice from d3d10.dll, then D3D10CreateDevice1 from
 *             d3d10_1.dll at feature level 10_1; "d3d10 9_3" creates only
 *             the second, at 9_3.
 *   d3d11     D3D11CreateDevice with the feature levels 11_1 down to 9_1.
 *   ddraw     DirectDraw's IDirect3D7::CreateDevice with
 *             IID_IDirect3DHALDevice on a render target surface.
 *
 * Each device gets a 64x64 render target in an 8-bit UNORM format, which it
 * clears to CLEAR_COLOR; the program reads the centre pixel back (LockRect on
 * a lockable back buffer, a copy to a staging texture and Map, or Lock) and
 * compares it with the clear color. The X8R8G8B8 targets of Direct3D 8 and 9
 * and DirectDraw have no alpha, so there it compares red, green and blue.
 * It prints the device it got, on which adapter, and a line for the readback,
 * and exits 0 when every device read back the clear color, else 1 with a line
 * that says what failed, or WATCHDOG_STATUS when a step hangs (step()).
 *
 * The DLLs are loaded at run time, so a run loads only those of its mode: a
 * process whose D3D8 is wined3d must not load mtld3d's d3d9.dll, and the
 * smoke test checks each run's DLLs.
 *
 * Without a renderer for wined3d, the step that finds none prints a line of
 * its own: Direct3DCreate8 or Direct3DCreate9 returns NULL; the dxgi.dll the
 * d3d10 and d3d11 modes ask for an adapter, after loading their own DLLs,
 * cannot create its factory
 * (DXGI_ERROR_UNSUPPORTED, from dxgi_factory_init when wined3d_create fails)
 * or has no adapter 0 (DXGI_ERROR_NOT_FOUND); DirectDraw falls back to
 * wined3d's no3d adapter and refuses a HAL device with DDERR_OUTOFMEMORY.
 *
 * The headers of Direct3D 7, 8 and 9 define the same types differently, so
 * the file is compiled once per part with SMOKE_PART set (main, d3d9, d3d8,
 * ddraw) and the objects are linked into one program. */

#define COBJMACROS
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " "
/* As a D3DCOLOR: alpha 0xff, red 0x33, green 0x66, blue 0xcc. */
#define CLEAR_COLOR 0xff3366ccu
#define TARGET_SIZE 64
#define WATCHDOG_SECONDS 5
#define WATCHDOG_STATUS 3

#define PART_MAIN 0
#define PART_D3D9 1
#define PART_D3D8 2
#define PART_DDRAW 3

#ifndef SMOKE_PART
#error "SMOKE_PART must be set"
#endif

/* The parts, each in an object of its own. */
int run_d3d9(HWND window);
int run_d3d8(HWND window);
int run_ddraw(HWND window);
/* check_pixel <api> <pixel> <mask>: print whether the bits of the D3DCOLOR
 * <pixel> in <mask> are those of CLEAR_COLOR, and return 0 if so, else 1. */
int check_pixel(const char *api, DWORD pixel, DWORD mask);
/* say <format> <args>: printf to stdout, which is fully buffered, then
 * flush it, so each line reaches the log in one write and the trace lines
 * of other threads cannot split it, as they split the pieces an unbuffered
 * printf writes one by one. */
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* step <name>: the program enters the step <name>. The watchdog thread ends
 * it with WATCHDOG_STATUS and a line naming the step when one takes more than
 * WATCHDOG_SECONDS, so a hang in a driver shows where it hung, well inside
 * the smoke test's limit for the whole run. A clean run took at most 1.2 s,
 * all its steps together. */
void step(const char *name);

#if SMOKE_PART == PART_D3D9 || SMOKE_PART == PART_D3D8

#if SMOKE_PART == PART_D3D9
#include <d3d9.h>
#define API "d3d9"
#define DLL "d3d9.dll"
#define CREATE "Direct3DCreate9"
#define RUN run_d3d9
typedef IDirect3D9 D3D;
typedef IDirect3DDevice9 DEVICE;
typedef IDirect3DSurface9 SURFACE;
typedef D3DADAPTER_IDENTIFIER9 IDENTIFIER;
#define D3D_GetAdapterIdentifier IDirect3D9_GetAdapterIdentifier
#define D3D_CreateDevice IDirect3D9_CreateDevice
#define D3D_Release IDirect3D9_Release
#define DEVICE_Clear IDirect3DDevice9_Clear
#define DEVICE_GetBackBuffer(d, s) IDirect3DDevice9_GetBackBuffer(d, 0, 0, D3DBACKBUFFER_TYPE_MONO, s)
#define DEVICE_Release IDirect3DDevice9_Release
#define SURFACE_LockRect IDirect3DSurface9_LockRect
#define SURFACE_UnlockRect IDirect3DSurface9_UnlockRect
#define SURFACE_Release IDirect3DSurface9_Release
#else
#include <d3d8.h>
#define API "d3d8"
#define DLL "d3d8.dll"
#define CREATE "Direct3DCreate8"
#define RUN run_d3d8
typedef IDirect3D8 D3D;
typedef IDirect3DDevice8 DEVICE;
typedef IDirect3DSurface8 SURFACE;
typedef D3DADAPTER_IDENTIFIER8 IDENTIFIER;
#define D3D_GetAdapterIdentifier IDirect3D8_GetAdapterIdentifier
#define D3D_CreateDevice IDirect3D8_CreateDevice
#define D3D_Release IDirect3D8_Release
#define DEVICE_Clear IDirect3DDevice8_Clear
#define DEVICE_GetBackBuffer(d, s) IDirect3DDevice8_GetBackBuffer(d, 0, D3DBACKBUFFER_TYPE_MONO, s)
#define DEVICE_Release IDirect3DDevice8_Release
#define SURFACE_LockRect IDirect3DSurface8_LockRect
#define SURFACE_UnlockRect IDirect3DSurface8_UnlockRect
#define SURFACE_Release IDirect3DSurface8_Release
#endif

typedef D3D *(WINAPI *PFN_Create)(UINT);

int RUN(HWND window)
{
    D3DPRESENT_PARAMETERS params = {0};
    IDENTIFIER id = {0};
    D3DLOCKED_RECT rect;
    PFN_Create create;
    SURFACE *surface;
    DEVICE *device;
    HMODULE module;
    DWORD pixel;
    HRESULT hr;
    D3D *d3d;

    step("LoadLibrary(" DLL ")");
    if (!(module = LoadLibraryA(DLL)))
    {
        say(PREFIX "cannot load %s, error %lu\n", DLL, GetLastError());
        return 1;
    }
    if (!(create = (PFN_Create)(void *)GetProcAddress(module, CREATE)))
    {
        say(PREFIX "%s has no %s\n", DLL, CREATE);
        return 1;
    }
    step(CREATE);
    if (!(d3d = create(D3D_SDK_VERSION)))
    {
        say(PREFIX "%s failed: wined3d has no adapter\n", CREATE);
        return 1;
    }
    if (FAILED(hr = D3D_GetAdapterIdentifier(d3d, D3DADAPTER_DEFAULT, 0, &id)))
    {
        say(PREFIX "GetAdapterIdentifier failed, %#lx\n", hr);
        return 1;
    }
    params.Windowed = TRUE;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;
    params.BackBufferWidth = TARGET_SIZE;
    params.BackBufferHeight = TARGET_SIZE;
    params.BackBufferFormat = D3DFMT_X8R8G8B8;
    params.Flags = D3DPRESENTFLAG_LOCKABLE_BACKBUFFER;
    params.hDeviceWindow = window;
    step(API " CreateDevice");
    hr = D3D_CreateDevice(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window,
                          D3DCREATE_SOFTWARE_VERTEXPROCESSING, &params, &device);
    if (FAILED(hr))
    {
        say(PREFIX "%s CreateDevice on %.512s failed, %#lx\n", API, id.Description, hr);
        return 1;
    }
    say(PREFIX "%s device on %.512s\n", API, id.Description);
    step(API " Clear");
    if (FAILED(hr = DEVICE_Clear(device, 0, NULL, D3DCLEAR_TARGET, CLEAR_COLOR, 1.0f, 0)))
    {
        say(PREFIX "%s Clear failed, %#lx\n", API, hr);
        return 1;
    }
    if (FAILED(hr = DEVICE_GetBackBuffer(device, &surface)))
    {
        say(PREFIX "%s GetBackBuffer failed, %#lx\n", API, hr);
        return 1;
    }
    step(API " LockRect of the back buffer");
    if (FAILED(hr = SURFACE_LockRect(surface, &rect, NULL, D3DLOCK_READONLY)))
    {
        say(PREFIX "%s LockRect of the back buffer failed, %#lx\n", API, hr);
        return 1;
    }
    pixel = *(DWORD *)((BYTE *)rect.pBits + (TARGET_SIZE / 2) * rect.Pitch + (TARGET_SIZE / 2) * 4);
    step(API " release");
    SURFACE_UnlockRect(surface);
    SURFACE_Release(surface);
    DEVICE_Release(device);
    D3D_Release(d3d);
    return check_pixel(API, pixel, 0x00ffffff);
}

#elif SMOKE_PART == PART_DDRAW

#include <ddraw.h>
#include <d3d.h>

typedef HRESULT (WINAPI *PFN_DirectDrawCreateEx)(GUID *, void **, REFIID, IUnknown *);

int run_ddraw(HWND window)
{
    DDDEVICEIDENTIFIER2 id = {0};
    PFN_DirectDrawCreateEx create;
    IDirect3DDevice7 *device;
    IDirectDrawSurface7 *surface;
    DDSURFACEDESC2 desc;
    IDirectDraw7 *ddraw;
    IDirect3D7 *d3d;
    HMODULE module;
    DWORD pixel;
    HRESULT hr;

    step("LoadLibrary(ddraw.dll)");
    if (!(module = LoadLibraryA("ddraw.dll")))
    {
        say(PREFIX "cannot load ddraw.dll, error %lu\n", GetLastError());
        return 1;
    }
    if (!(create = (PFN_DirectDrawCreateEx)(void *)GetProcAddress(module, "DirectDrawCreateEx")))
    {
        say(PREFIX "ddraw.dll has no DirectDrawCreateEx\n");
        return 1;
    }
    step("DirectDrawCreateEx");
    if (FAILED(hr = create(NULL, (void **)&ddraw, &IID_IDirectDraw7, NULL)))
    {
        say(PREFIX "DirectDrawCreateEx failed, %#lx\n", hr);
        return 1;
    }
    if (FAILED(hr = IDirectDraw7_SetCooperativeLevel(ddraw, window, DDSCL_NORMAL)))
    {
        say(PREFIX "ddraw SetCooperativeLevel failed, %#lx\n", hr);
        return 1;
    }
    if (FAILED(hr = IDirectDraw7_QueryInterface(ddraw, &IID_IDirect3D7, (void **)&d3d)))
    {
        say(PREFIX "ddraw has no IDirect3D7, %#lx\n", hr);
        return 1;
    }
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT;
    desc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN | DDSCAPS_3DDEVICE;
    desc.dwWidth = TARGET_SIZE;
    desc.dwHeight = TARGET_SIZE;
    desc.ddpfPixelFormat.dwSize = sizeof(desc.ddpfPixelFormat);
    desc.ddpfPixelFormat.dwFlags = DDPF_RGB;
    desc.ddpfPixelFormat.dwRGBBitCount = 32;
    desc.ddpfPixelFormat.dwRBitMask = 0x00ff0000;
    desc.ddpfPixelFormat.dwGBitMask = 0x0000ff00;
    desc.ddpfPixelFormat.dwBBitMask = 0x000000ff;
    if (FAILED(hr = IDirectDraw7_CreateSurface(ddraw, &desc, &surface, NULL)))
    {
        say(PREFIX "ddraw CreateSurface of the render target failed, %#lx\n", hr);
        return 1;
    }
    step("ddraw CreateDevice");
    hr = IDirect3D7_CreateDevice(d3d, &IID_IDirect3DHALDevice, surface, &device);
    if (hr == DDERR_OUTOFMEMORY)
    {
        say(PREFIX "ddraw has no HAL device\n");
        return 1;
    }
    if (FAILED(hr))
    {
        say(PREFIX "ddraw CreateDevice of a HAL device failed, %#lx\n", hr);
        return 1;
    }
    IDirectDraw7_GetDeviceIdentifier(ddraw, &id, 0);
    say(PREFIX "ddraw HAL device on %.512s\n", id.szDescription);
    step("ddraw Clear");
    if (FAILED(hr = IDirect3DDevice7_Clear(device, 0, NULL, D3DCLEAR_TARGET, CLEAR_COLOR, 0.0f, 0)))
    {
        say(PREFIX "ddraw Clear failed, %#lx\n", hr);
        return 1;
    }
    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    step("ddraw Lock of the render target");
    if (FAILED(hr = IDirectDrawSurface7_Lock(surface, NULL, &desc, DDLOCK_READONLY | DDLOCK_WAIT, NULL)))
    {
        say(PREFIX "ddraw Lock of the render target failed, %#lx\n", hr);
        return 1;
    }
    pixel = *(DWORD *)((BYTE *)desc.lpSurface + (TARGET_SIZE / 2) * desc.lPitch + (TARGET_SIZE / 2) * 4);
    step("ddraw release");
    IDirectDrawSurface7_Unlock(surface, NULL);
    IDirect3DDevice7_Release(device);
    IDirectDrawSurface7_Release(surface);
    IDirect3D7_Release(d3d);
    IDirectDraw7_Release(ddraw);
    return check_pixel("ddraw", pixel, 0x00ffffff);
}

#elif SMOKE_PART == PART_MAIN

#include <dxgi.h>
#include <d3d10_1.h>
#include <d3d11.h>

typedef HRESULT (WINAPI *PFN_CreateDXGIFactory)(REFIID, void **);
typedef HRESULT (WINAPI *PFN_D3D10CreateDevice)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT,
                                                UINT, ID3D10Device **);
typedef HRESULT (WINAPI *PFN_D3D10CreateDevice1)(IDXGIAdapter *, D3D10_DRIVER_TYPE, HMODULE, UINT,
                                                 D3D10_FEATURE_LEVEL1, UINT, ID3D10Device1 **);

static const char *volatile step_name = "start";
static volatile LONG step_count;

void say(const char *format, ...)
{
    va_list args;

    va_start(args, format);
    vfprintf(stdout, format, args);
    va_end(args);
    fflush(stdout);
}

void step(const char *name)
{
    step_name = name;
    InterlockedIncrement(&step_count);
}

static DWORD WINAPI watchdog(void *arg)
{
    LONG last = -1;
    unsigned int idle = 0;

    (void)arg;
    for (;;)
    {
        Sleep(1000);
        if (step_count != last)
        {
            last = step_count;
            idle = 0;
            continue;
        }
        if (++idle < WATCHDOG_SECONDS)
            continue;
        say(PREFIX "no progress for %u s in %s\n", WATCHDOG_SECONDS, step_name);
        TerminateProcess(GetCurrentProcess(), WATCHDOG_STATUS);
    }
}

int check_pixel(const char *api, DWORD pixel, DWORD mask)
{
    if ((pixel & mask) != (CLEAR_COLOR & mask))
    {
        say(PREFIX "%s read back %#010lx, not the clear color %#010x\n", api, pixel,
            CLEAR_COLOR);
        return 1;
    }
    say(PREFIX "%s reads back the clear color %#010x\n", api, CLEAR_COLOR);
    return 0;
}

/* The D3DCOLOR of an R8G8B8A8 texel, whose bytes are red, green, blue and
 * alpha. */
static DWORD from_rgba(DWORD texel)
{
    return (texel & 0xff00ff00) | ((texel & 0xff) << 16) | ((texel >> 16) & 0xff);
}

static const char *level_name(D3D_FEATURE_LEVEL level)
{
    switch (level)
    {
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_9_3: return "9_3";
    case D3D_FEATURE_LEVEL_9_2: return "9_2";
    case D3D_FEATURE_LEVEL_9_1: return "9_1";
    default: return "unknown";
    }
}

/* The render target and the staging copy of the Direct3D 11 devices. */
static void texture_desc(D3D11_TEXTURE2D_DESC *desc, BOOL staging)
{
    memset(desc, 0, sizeof(*desc));
    desc->Width = TARGET_SIZE;
    desc->Height = TARGET_SIZE;
    desc->MipLevels = 1;
    desc->ArraySize = 1;
    desc->Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc->SampleDesc.Count = 1;
    desc->Usage = staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT;
    desc->BindFlags = staging ? 0 : D3D11_BIND_RENDER_TARGET;
    desc->CPUAccessFlags = staging ? D3D11_CPU_ACCESS_READ : 0;
}

/* The same for the Direct3D 10 and 10.1 devices. */
static void texture_desc10(D3D10_TEXTURE2D_DESC *desc, BOOL staging)
{
    memset(desc, 0, sizeof(*desc));
    desc->Width = TARGET_SIZE;
    desc->Height = TARGET_SIZE;
    desc->MipLevels = 1;
    desc->ArraySize = 1;
    desc->Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc->SampleDesc.Count = 1;
    desc->Usage = staging ? D3D10_USAGE_STAGING : D3D10_USAGE_DEFAULT;
    desc->BindFlags = staging ? 0 : D3D10_BIND_RENDER_TARGET;
    desc->CPUAccessFlags = staging ? D3D10_CPU_ACCESS_READ : 0;
}

static const float clear_rgba[4] = {0x33 / 255.0f, 0x66 / 255.0f, 0xcc / 255.0f, 1.0f};

/* find_adapter <mode> <name>: the first adapter of the dxgi.dll the process
 * gets, with its description in <name>, or NULL when there is none, which it
 * reports as "<mode> found no adapter". */
static IDXGIAdapter *find_adapter(const char *mode, char name[256])
{
    PFN_CreateDXGIFactory create;
    DXGI_ADAPTER_DESC desc;
    IDXGIFactory *factory;
    IDXGIAdapter *adapter;
    HMODULE module;
    HRESULT hr;

    step("LoadLibrary(dxgi.dll)");
    if (!(module = LoadLibraryA("dxgi.dll")))
    {
        say(PREFIX "cannot load dxgi.dll, error %lu\n", GetLastError());
        return NULL;
    }
    if (!(create = (PFN_CreateDXGIFactory)(void *)GetProcAddress(module, "CreateDXGIFactory")))
    {
        say(PREFIX "dxgi.dll has no CreateDXGIFactory\n");
        return NULL;
    }
    step("CreateDXGIFactory");
    if (FAILED(hr = create(&IID_IDXGIFactory, (void **)&factory)))
    {
        if (hr == DXGI_ERROR_UNSUPPORTED)
            say(PREFIX "%s found no adapter: CreateDXGIFactory failed, %#lx\n", mode, hr);
        else
            say(PREFIX "%s CreateDXGIFactory failed, %#lx\n", mode, hr);
        return NULL;
    }
    step("EnumAdapters(0)");
    hr = IDXGIFactory_EnumAdapters(factory, 0, &adapter);
    IDXGIFactory_Release(factory);
    if (hr == DXGI_ERROR_NOT_FOUND)
    {
        say(PREFIX "%s found no adapter: EnumAdapters(0) returned DXGI_ERROR_NOT_FOUND\n", mode);
        return NULL;
    }
    if (FAILED(hr))
    {
        say(PREFIX "%s EnumAdapters(0) failed, %#lx\n", mode, hr);
        return NULL;
    }
    if (FAILED(hr = IDXGIAdapter_GetDesc(adapter, &desc)))
    {
        say(PREFIX "%s GetDesc of adapter 0 failed, %#lx\n", mode, hr);
        IDXGIAdapter_Release(adapter);
        return NULL;
    }
    WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, 256, NULL, NULL);
    return adapter;
}

static FARPROC get_proc(const char *dll, const char *name)
{
    HMODULE module;
    FARPROC proc;

    if (!(module = LoadLibraryA(dll)))
    {
        say(PREFIX "cannot load %s, error %lu\n", dll, GetLastError());
        return NULL;
    }
    if (!(proc = GetProcAddress(module, name)))
        say(PREFIX "%s has no %s\n", dll, name);
    return proc;
}

/* Clear a render target of the Direct3D 10 or 10.1 device <device> and read
 * it back, as <api>. */
static int readback_d3d10(const char *api, ID3D10Device *device)
{
    D3D10_TEXTURE2D_DESC desc;
    D3D10_MAPPED_TEXTURE2D map;
    ID3D10RenderTargetView *view;
    ID3D10Texture2D *target, *staging;
    DWORD pixel;
    HRESULT hr;

    step("Direct3D 10 CreateTexture2D");
    texture_desc10(&desc, FALSE);
    if (FAILED(hr = ID3D10Device_CreateTexture2D(device, &desc, NULL, &target)))
    {
        say(PREFIX "%s CreateTexture2D of the render target failed, %#lx\n", api, hr);
        return 1;
    }
    texture_desc10(&desc, TRUE);
    if (FAILED(hr = ID3D10Device_CreateTexture2D(device, &desc, NULL, &staging)))
    {
        say(PREFIX "%s CreateTexture2D of the staging texture failed, %#lx\n", api, hr);
        return 1;
    }
    if (FAILED(hr = ID3D10Device_CreateRenderTargetView(device, (ID3D10Resource *)target, NULL, &view)))
    {
        say(PREFIX "%s CreateRenderTargetView failed, %#lx\n", api, hr);
        return 1;
    }
    step("Direct3D 10 ClearRenderTargetView and CopyResource");
    ID3D10Device_ClearRenderTargetView(device, view, clear_rgba);
    ID3D10Device_CopyResource(device, (ID3D10Resource *)staging, (ID3D10Resource *)target);
    step("Direct3D 10 Map of the staging texture");
    if (FAILED(hr = ID3D10Texture2D_Map(staging, 0, D3D10_MAP_READ, 0, &map)))
    {
        say(PREFIX "%s Map of the staging texture failed, %#lx\n", api, hr);
        return 1;
    }
    pixel = from_rgba(*(DWORD *)((BYTE *)map.pData + (TARGET_SIZE / 2) * map.RowPitch + (TARGET_SIZE / 2) * 4));
    step("Direct3D 10 release of the textures");
    ID3D10Texture2D_Unmap(staging, 0);
    ID3D10RenderTargetView_Release(view);
    ID3D10Texture2D_Release(staging);
    ID3D10Texture2D_Release(target);
    return check_pixel(api, pixel, 0xffffffff);
}

/* The d3d10 mode: D3D10CreateDevice and D3D10CreateDevice1 at 10_1, or with
 * <level> "9_3" only the second, at 9_3. Its DLLs load before dxgi.dll looks
 * for an adapter, so a run without one loads them too. */
static int run_d3d10(const char *level)
{
    PFN_D3D10CreateDevice1 create1;
    PFN_D3D10CreateDevice create = NULL;
    D3D10_FEATURE_LEVEL1 want;
    IDXGIAdapter *adapter;
    ID3D10Device1 *device1;
    ID3D10Device *device;
    char name[256];
    HRESULT hr;
    int failed;

    if (!level)
        want = D3D10_FEATURE_LEVEL_10_1;
    else if (!strcmp(level, "9_3"))
        want = D3D10_FEATURE_LEVEL_9_3;
    else
    {
        say(PREFIX "d3d10 has no feature level argument %s\n", level);
        return 1;
    }
    step("LoadLibrary(d3d10.dll)");
    if (!level && !(create = (PFN_D3D10CreateDevice)(void *)get_proc("d3d10.dll", "D3D10CreateDevice")))
        return 1;
    step("LoadLibrary(d3d10_1.dll)");
    if (!(create1 = (PFN_D3D10CreateDevice1)(void *)get_proc("d3d10_1.dll", "D3D10CreateDevice1")))
        return 1;
    if (!(adapter = find_adapter("d3d10", name)))
        return 1;
    if (create)
    {
        step("D3D10CreateDevice");
        hr = create(adapter, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &device);
        if (FAILED(hr))
        {
            say(PREFIX "D3D10CreateDevice on %s failed, %#lx\n", name, hr);
            return 1;
        }
        say(PREFIX "d3d10 device on %s\n", name);
        failed = readback_d3d10("d3d10", device);
        step("d3d10 release");
        ID3D10Device_Release(device);
        if (failed)
            return 1;
    }
    step("D3D10CreateDevice1");
    hr = create1(adapter, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, want, D3D10_1_SDK_VERSION, &device1);
    if (FAILED(hr))
    {
        say(PREFIX "D3D10CreateDevice1 at feature level %s on %s failed, %#lx\n",
            level_name((D3D_FEATURE_LEVEL)want), name, hr);
        return 1;
    }
    say(PREFIX "d3d10_1 device at feature level %s on %s\n",
        level_name((D3D_FEATURE_LEVEL)ID3D10Device1_GetFeatureLevel(device1)), name);
    failed = readback_d3d10("d3d10_1", (ID3D10Device *)device1);
    step("d3d10_1 release");
    ID3D10Device1_Release(device1);
    IDXGIAdapter_Release(adapter);
    return failed;
}

static int run_d3d11(void)
{
    static const D3D_FEATURE_LEVEL levels[] =
    {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2,
        D3D_FEATURE_LEVEL_9_1,
    };
    ID3D11Texture2D *target, *staging;
    ID3D11RenderTargetView *view;
    PFN_D3D11_CREATE_DEVICE create;
    ID3D11DeviceContext *context;
    D3D11_MAPPED_SUBRESOURCE map;
    D3D11_TEXTURE2D_DESC desc;
    D3D_FEATURE_LEVEL level;
    IDXGIAdapter *adapter;
    ID3D11Device *device;
    char name[256];
    DWORD pixel;
    HRESULT hr;

    step("LoadLibrary(d3d11.dll)");
    if (!(create = (PFN_D3D11_CREATE_DEVICE)(void *)get_proc("d3d11.dll", "D3D11CreateDevice")))
        return 1;
    if (!(adapter = find_adapter("d3d11", name)))
        return 1;
    step("D3D11CreateDevice");
    hr = create(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, levels, ARRAYSIZE(levels),
                D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(hr))
    {
        say(PREFIX "D3D11CreateDevice on %s failed, %#lx\n", name, hr);
        return 1;
    }
    say(PREFIX "d3d11 device at feature level %s on %s\n", level_name(level), name);
    step("d3d11 CreateTexture2D");
    texture_desc(&desc, FALSE);
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &target)))
    {
        say(PREFIX "d3d11 CreateTexture2D of the render target failed, %#lx\n", hr);
        return 1;
    }
    texture_desc(&desc, TRUE);
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &staging)))
    {
        say(PREFIX "d3d11 CreateTexture2D of the staging texture failed, %#lx\n", hr);
        return 1;
    }
    if (FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)target, NULL, &view)))
    {
        say(PREFIX "d3d11 CreateRenderTargetView failed, %#lx\n", hr);
        return 1;
    }
    step("d3d11 ClearRenderTargetView and CopyResource");
    ID3D11DeviceContext_ClearRenderTargetView(context, view, clear_rgba);
    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)target);
    step("d3d11 Map of the staging texture");
    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
    {
        say(PREFIX "d3d11 Map of the staging texture failed, %#lx\n", hr);
        return 1;
    }
    pixel = from_rgba(*(DWORD *)((BYTE *)map.pData + (TARGET_SIZE / 2) * map.RowPitch + (TARGET_SIZE / 2) * 4));
    step("d3d11 release");
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    ID3D11RenderTargetView_Release(view);
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(target);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    IDXGIAdapter_Release(adapter);
    return check_pixel("d3d11", pixel, 0xffffffff);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    HWND window;
    int failed;

    setvbuf(stdout, NULL, _IOFBF, 4096);
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    step("CreateWindow");
    window = CreateWindowA("static", "wine-build smoke test", WS_OVERLAPPEDWINDOW, 0, 0,
                           TARGET_SIZE, TARGET_SIZE, NULL, NULL, NULL, NULL);
    if (!window)
    {
        say(PREFIX "cannot create a window, error %lu\n", GetLastError());
        return 1;
    }
    if (!strcmp(mode, "d3d9"))
        failed = run_d3d9(window);
#ifdef __i386__
    else if (!strcmp(mode, "d3d8"))
        failed = run_d3d8(window);
#endif
    else if (!strcmp(mode, "d3d10"))
        failed = run_d3d10(argc > 2 ? argv[2] : NULL);
    else if (!strcmp(mode, "d3d11"))
        failed = run_d3d11();
    else if (!strcmp(mode, "ddraw"))
        failed = run_ddraw(window);
    else
    {
        say(PREFIX "unknown mode '%s'\n", mode);
        failed = 1;
    }
    DestroyWindow(window);
    return failed;
}

#else
#error "unknown SMOKE_PART"
#endif
