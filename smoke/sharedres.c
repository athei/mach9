/* The program bundle-wine.sh builds for x86_64, i686 and aarch64 and runs
 * under the bundled wine to check that a Direct3D 11 texture one process
 * draws can be opened and drawn by another through a DXGI shared handle with
 * a keyed mutex, as the Rockstar Games Launcher hands the textures its helper
 * process draws to its main process.
 *
 * Run without arguments, it (the parent) creates a device and two 64x64
 * B8G8R8A8_UNORM textures with a keyed mutex: a legacy shared one, whose
 * handle from IDXGIResource::GetSharedHandle is global and valid in any
 * process, and one whose NT handle from IDXGIResource1::CreateSharedHandle
 * is inheritable. It acquires key 0 of each, clears the texture to a color
 * of its own and releases key 1. It then starts itself as a second process
 * (child) with the two texture handle values and those of two inheritable
 * events, ready and done, on its command line and its handles inherited.
 * The child creates its own device, opens the textures with
 * OpenSharedResource and OpenSharedResource1, acquires key 1 of each, reads
 * one pixel back and checks the parent's color, clears the texture to
 * another color and releases key 2. It then waits until its GPU work is
 * done, since a process that exits while one of its threads is inside a
 * Metal call can be killed at exit (athei/mach9#234), sets ready and stays
 * alive until the parent sets done, as a launcher's helper process does.
 * The parent waits for ready, or for the child's exit, which fails the run,
 * acquires key 2 of each texture, checks the child's color, sets done and
 * waits for the child to exit with 0.
 *
 * Each process prints one line per texture it read back, and the parent
 * then prints "shared resources ok" and exits with 0. A failed step prints
 * why, with its HRESULT or error code, and the process exits with:
 *
 *  1  a pixel read back is not the color the other process cleared to
 *  2  D3D11CreateDevice failed
 *  3  CreateTexture2D, CreateRenderTargetView or CreateQuery failed
 *  4  QueryInterface for IDXGIResource, IDXGIResource1, ID3D11Device1 or
 *     IDXGIKeyedMutex failed
 *  5  GetSharedHandle or CreateSharedHandle failed
 *  6  OpenSharedResource or OpenSharedResource1 failed
 *  7  AcquireSync did not return S_OK; WAIT_TIMEOUT (0x102) after 5 s
 *  8  ReleaseSync failed
 *  9  Map of the staging texture failed
 * 10  the child's GPU work was not done 5 s after its last ReleaseSync
 * 11  CreateEvent or CreateProcess failed, or the child neither set ready
 *     nor exited within 20 s, or did not exit within 20 s of done (the
 *     parent then kills it), or it exited with a status not in this list,
 *     such as that of a crash
 * 12  the child waited 20 s for done
 *
 * When the child fails, the parent prints the child's exit status and exits
 * with it, or with 11 for a status not in this list. When the parent fails,
 * it sets done first, so that the child exits without waiting. */

#define COBJMACROS
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <initguid.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>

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

#define TEXTURE_SIZE 64
/* The pixel read back */
#define PIXEL_X 32
#define PIXEL_Y 32
/* How long AcquireSync and the child's wait for its GPU work may take, and
   how long the parent waits for the child */
#define SYNC_TIMEOUT 5000
#define CHILD_TIMEOUT 20000

enum status
{
    STATUS_PIXEL = 1,
    STATUS_DEVICE,
    STATUS_CREATE,
    STATUS_QUERY,
    STATUS_SHARE,
    STATUS_OPEN,
    STATUS_ACQUIRE,
    STATUS_RELEASE,
    STATUS_MAP,
    STATUS_IDLE,
    STATUS_CHILD,
    STATUS_DONE,
};

/* The two textures and the color each process clears them to, as
   ClearRenderTargetView takes it and as a B8G8R8A8_UNORM pixel reads back.
   No color is another one with red and blue swapped. */
static const struct
{
    const char *what;
    BOOL nt_handle;
    float parent_color[4], child_color[4];
    UINT parent_pixel, child_pixel;
} textures[] = {
    {"legacy shared", FALSE, {1.0f, 0.4f, 0.0f, 1.0f}, {0.0f, 0.6f, 1.0f, 1.0f}, 0xffff6600, 0xff0099ff},
    {"NT handle", TRUE, {0.2f, 1.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.8f, 1.0f}, 0xff33ff00, 0xffff00cc},
};

static const char *role = "parent";
/* The parent's done event, which fail sets so that the child exits */
static HANDLE parent_done;

/* Print why a step failed; texture is the name of the texture it failed on,
   or NULL. */
static void report(const char *what, const char *texture, unsigned long code)
{
    if (texture)
        printf(PREFIX "shared resources failed: %s: %s of the %s texture (0x%08lx)\n", role, what, texture, code);
    else
        printf(PREFIX "shared resources failed: %s: %s (0x%08lx)\n", role, what, code);
    fflush(stdout);
}

static void fail(const char *what, const char *texture, unsigned long code, int status)
{
    report(what, texture, code);
    if (parent_done)
        SetEvent(parent_done);
    ExitProcess(status);
}

static HANDLE create_inherited_event(void)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE event;

    if (!(event = CreateEventA(&sa, TRUE, FALSE, NULL)))
        fail("CreateEvent", NULL, GetLastError(), STATUS_CHILD);
    return event;
}

/* Wait for the child to exit and fail with its exit status if it is not 0.
   A status that is none of ours, such as the NTSTATUS of a crash, would
   lose its high bits in the unix exit status and could read as one of ours,
   so the parent exits with STATUS_CHILD for it and prints it in full. */
static void wait_child(HANDLE process)
{
    DWORD code, ret;

    if ((ret = WaitForSingleObject(process, CHILD_TIMEOUT)) != WAIT_OBJECT_0)
    {
        TerminateProcess(process, STATUS_CHILD);
        fail("waiting for the child to exit", NULL, ret, STATUS_CHILD);
    }
    if (!GetExitCodeProcess(process, &code))
        fail("GetExitCodeProcess", NULL, GetLastError(), STATUS_CHILD);
    if (code)
        fail("the child's exit status", NULL, code, code <= STATUS_DONE ? (int)code : STATUS_CHILD);
}

/* Start this program with the arguments, with its inheritable handles
   inherited and its output going where this process's goes. */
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
        fail("CreateProcess", NULL, GetLastError(), STATUS_CHILD);
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static ID3D11Device *create_device(ID3D11DeviceContext **context)
{
    static const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    ID3D11Device *device;
    HRESULT hr;

    if (FAILED(hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                      ARRAYSIZE(levels), D3D11_SDK_VERSION, &device, NULL, context)))
        fail("D3D11CreateDevice", NULL, hr, STATUS_DEVICE);
    return device;
}

/* A shared texture with the misc flags, or with texture NULL the staging
   texture pixels are read back through */
static ID3D11Texture2D *create_texture(ID3D11Device *device, UINT misc, const char *texture)
{
    D3D11_TEXTURE2D_DESC desc = {0};
    ID3D11Texture2D *out;
    HRESULT hr;

    desc.Width = TEXTURE_SIZE;
    desc.Height = TEXTURE_SIZE;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = texture ? D3D11_USAGE_DEFAULT : D3D11_USAGE_STAGING;
    desc.BindFlags = texture ? D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE : 0;
    desc.CPUAccessFlags = texture ? 0 : D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = misc;
    if (FAILED(hr = ID3D11Device_CreateTexture2D(device, &desc, NULL, &out)))
        fail(texture ? "CreateTexture2D" : "CreateTexture2D of the staging texture", texture, hr, STATUS_CREATE);
    return out;
}

static IDXGIKeyedMutex *keyed_mutex(ID3D11Texture2D *texture, const char *what)
{
    IDXGIKeyedMutex *mutex;
    HRESULT hr;

    if (FAILED(hr = ID3D11Texture2D_QueryInterface(texture, &IID_IDXGIKeyedMutex, (void **)&mutex)))
        fail("QueryInterface for IDXGIKeyedMutex", what, hr, STATUS_QUERY);
    return mutex;
}

/* AcquireSync returns WAIT_TIMEOUT and WAIT_ABANDONED as success codes, so
   anything but S_OK fails. */
static void acquire(IDXGIKeyedMutex *mutex, UINT key, const char *what)
{
    char step[32];
    HRESULT hr;

    if ((hr = IDXGIKeyedMutex_AcquireSync(mutex, key, SYNC_TIMEOUT)) != S_OK)
    {
        snprintf(step, sizeof(step), "AcquireSync(%u)", key);
        fail(step, what, hr, STATUS_ACQUIRE);
    }
}

static void release(IDXGIKeyedMutex *mutex, UINT key, const char *what)
{
    char step[32];
    HRESULT hr;

    if (FAILED(hr = IDXGIKeyedMutex_ReleaseSync(mutex, key)))
    {
        snprintf(step, sizeof(step), "ReleaseSync(%u)", key);
        fail(step, what, hr, STATUS_RELEASE);
    }
}

static void clear(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture, const float *color,
                  const char *what)
{
    ID3D11RenderTargetView *rtv;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)texture, NULL, &rtv)))
        fail("CreateRenderTargetView", what, hr, STATUS_CREATE);
    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, color);
    ID3D11DeviceContext_Flush(context);
    ID3D11RenderTargetView_Release(rtv);
}

static UINT read_pixel(ID3D11DeviceContext *context, ID3D11Texture2D *staging, ID3D11Texture2D *texture,
                       const char *what)
{
    D3D11_MAPPED_SUBRESOURCE map;
    HRESULT hr;
    UINT pixel;

    ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)staging, (ID3D11Resource *)texture);
    if (FAILED(hr = ID3D11DeviceContext_Map(context, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)))
        fail("Map of the staging copy", what, hr, STATUS_MAP);
    pixel = ((const UINT *)((const BYTE *)map.pData + PIXEL_Y * map.RowPitch))[PIXEL_X];
    ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)staging, 0);
    return pixel;
}

static void check_pixel(UINT pixel, UINT expected, const char *what)
{
    if (pixel == expected)
        return;
    printf(PREFIX "shared resources failed: %s: the %s texture reads 0x%08x, expected 0x%08x\n", role, what, pixel,
           expected);
    fflush(stdout);
    if (parent_done)
        SetEvent(parent_done);
    ExitProcess(STATUS_PIXEL);
}

/* Wait until the GPU has done the work submitted so far, through an event
   query ended after it. */
static void wait_idle(ID3D11Device *device, ID3D11DeviceContext *context)
{
    D3D11_QUERY_DESC desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *query;
    DWORD start;
    BOOL done = FALSE;
    HRESULT hr;

    if (FAILED(hr = ID3D11Device_CreateQuery(device, &desc, &query)))
        fail("CreateQuery", NULL, hr, STATUS_CREATE);
    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_Flush(context);
    start = GetTickCount();
    while ((hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query, &done, sizeof(done), 0)) == S_FALSE)
    {
        if (GetTickCount() - start > SYNC_TIMEOUT)
            fail("waiting for the GPU work to be done", NULL, WAIT_TIMEOUT, STATUS_IDLE);
        Sleep(1);
    }
    if (hr != S_OK || !done)
        fail("GetData of the event query", NULL, hr, STATUS_IDLE);
    ID3D11Query_Release(query);
}

/* The second process: open both textures, check the parent's colors, clear
   them to the child's, set ready and wait for done. */
static int child(HANDLE handles[2], HANDLE ready, HANDLE done)
{
    DWORD ret;
    ID3D11Texture2D *staging, *texture;
    ID3D11DeviceContext *context;
    IDXGIKeyedMutex *mutex;
    ID3D11Device1 *device1;
    ID3D11Device *device;
    unsigned int i;
    HRESULT hr;
    UINT pixel;

    role = "child";
    device = create_device(&context);
    staging = create_texture(device, 0, NULL);
    if (FAILED(hr = ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&device1)))
        fail("QueryInterface for ID3D11Device1", NULL, hr, STATUS_QUERY);

    for (i = 0; i < ARRAYSIZE(textures); i++)
    {
        const char *what = textures[i].what;

        if (textures[i].nt_handle)
            hr = ID3D11Device1_OpenSharedResource1(device1, handles[i], &IID_ID3D11Texture2D, (void **)&texture);
        else
            hr = ID3D11Device_OpenSharedResource(device, handles[i], &IID_ID3D11Texture2D, (void **)&texture);
        if (FAILED(hr))
            fail(textures[i].nt_handle ? "OpenSharedResource1" : "OpenSharedResource", what, hr, STATUS_OPEN);
        mutex = keyed_mutex(texture, what);
        acquire(mutex, 1, what);
        pixel = read_pixel(context, staging, texture, what);
        check_pixel(pixel, textures[i].parent_pixel, what);
        clear(device, context, texture, textures[i].child_color, what);
        release(mutex, 2, what);
        printf(PREFIX "shared resources: child read the parent's 0x%08x from the %s texture\n", pixel, what);
        IDXGIKeyedMutex_Release(mutex);
        ID3D11Texture2D_Release(texture);
    }

    wait_idle(device, context);
    fflush(stdout);
    SetEvent(ready);
    if ((ret = WaitForSingleObject(done, CHILD_TIMEOUT)) != WAIT_OBJECT_0)
        fail("waiting for the parent's done", NULL, ret, STATUS_DONE);
    return 0;
}

int main(int argc, char **argv)
{
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    ID3D11Texture2D *shared[ARRAYSIZE(textures)], *staging;
    IDXGIKeyedMutex *mutexes[ARRAYSIZE(textures)];
    /* The parent's wait for the child: its ready event and its process */
    HANDLE handles[ARRAYSIZE(textures)], waits[2];
    ID3D11DeviceContext *context;
    IDXGIResource1 *resource1;
    IDXGIResource *resource;
    ID3D11Device *device;
    unsigned int i;
    char args[128];
    UINT pixel;
    HRESULT hr;
    DWORD ret;

    if (argc == 6 && !strcmp(argv[1], "child"))
    {
        handles[0] = (HANDLE)(UINT_PTR)strtoull(argv[2], NULL, 0);
        handles[1] = (HANDLE)(UINT_PTR)strtoull(argv[3], NULL, 0);
        return child(handles, (HANDLE)(UINT_PTR)strtoull(argv[4], NULL, 0),
                     (HANDLE)(UINT_PTR)strtoull(argv[5], NULL, 0));
    }

    device = create_device(&context);
    staging = create_texture(device, 0, NULL);
    for (i = 0; i < ARRAYSIZE(textures); i++)
    {
        const char *what = textures[i].what;

        if (textures[i].nt_handle)
        {
            shared[i] = create_texture(
                device, D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, what);
            if (FAILED(hr = ID3D11Texture2D_QueryInterface(shared[i], &IID_IDXGIResource1, (void **)&resource1)))
                fail("QueryInterface for IDXGIResource1", what, hr, STATUS_QUERY);
            if (FAILED(hr = IDXGIResource1_CreateSharedHandle(
                           resource1, &sa, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, NULL, &handles[i])))
                fail("CreateSharedHandle", what, hr, STATUS_SHARE);
            IDXGIResource1_Release(resource1);
        }
        else
        {
            shared[i] = create_texture(device, D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, what);
            if (FAILED(hr = ID3D11Texture2D_QueryInterface(shared[i], &IID_IDXGIResource, (void **)&resource)))
                fail("QueryInterface for IDXGIResource", what, hr, STATUS_QUERY);
            if (FAILED(hr = IDXGIResource_GetSharedHandle(resource, &handles[i])))
                fail("GetSharedHandle", what, hr, STATUS_SHARE);
            IDXGIResource_Release(resource);
        }
        mutexes[i] = keyed_mutex(shared[i], what);
        acquire(mutexes[i], 0, what);
        clear(device, context, shared[i], textures[i].parent_color, what);
        release(mutexes[i], 1, what);
    }

    /* The full handle values: a legacy shared handle need not fit in 32
       bits the way a handle of the process's table does. */
    waits[0] = create_inherited_event();
    parent_done = create_inherited_event();
    snprintf(args, sizeof(args), "child %#llx %#llx %#llx %#llx", (unsigned long long)(UINT_PTR)handles[0],
             (unsigned long long)(UINT_PTR)handles[1], (unsigned long long)(UINT_PTR)waits[0],
             (unsigned long long)(UINT_PTR)parent_done);
    waits[1] = start_self(args);

    /* The child's ready, or its exit, which fails the run with its status */
    ret = WaitForMultipleObjects(2, waits, FALSE, CHILD_TIMEOUT);
    if (ret == WAIT_OBJECT_0 + 1)
    {
        wait_child(waits[1]);
        fail("the child exited without setting ready", NULL, 0, STATUS_CHILD);
    }
    if (ret != WAIT_OBJECT_0)
    {
        TerminateProcess(waits[1], STATUS_CHILD);
        fail("waiting for the child's ready", NULL, ret, STATUS_CHILD);
    }

    for (i = 0; i < ARRAYSIZE(textures); i++)
    {
        const char *what = textures[i].what;

        acquire(mutexes[i], 2, what);
        pixel = read_pixel(context, staging, shared[i], what);
        check_pixel(pixel, textures[i].child_pixel, what);
        printf(PREFIX "shared resources: parent read the child's 0x%08x from the %s texture\n", pixel, what);
    }
    SetEvent(parent_done);
    wait_child(waits[1]);
    printf(PREFIX "shared resources ok\n");
    return 0;
}
