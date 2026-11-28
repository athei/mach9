/* The program bundle-wine.sh builds for x86_64 and aarch64 and runs under the
 * bundled wine to check that wined3d's command stream thread reads each
 * packet of its queue only after the client has written it (mach9 #104).
 *
 * The client publishes a packet by storing the queue's head with release
 * semantics; the command stream thread has to load the head with acquire
 * semantics before it reads the packet. With a plain load, arm64 lets it read
 * the packet size before the client's stores are visible. In queue memory not
 * written yet that size is 0, which the thread takes for an empty packet: it
 * steps 8 bytes into the real one, parses command data as packet headers and
 * ends on "Invalid opcode", or runs a handler on the wrong data. The client
 * then waits for it for ever, or the process faults.
 *
 * Every queue is new and zeroed, and the read can only see zeros in its first
 * lap, so the program creates ddraw objects one after the other, each with a
 * new wined3d device and so a new command stream thread and queue. Each is fed
 * CALLS small commands (SetColorKey on an offscreen surface), with a colour
 * fill every few calls on some devices and a short pause after every call on
 * others, so that the command stream thread catches up with the client again
 * and again, the point where the stale read happens. Then a Lock waits for the
 * thread and everything is released, which stops it. It runs for SECONDS.
 *
 * The check needs the command stream thread. wined3d runs without one when its
 * adapter has no fences, as the no3d adapter ddraw falls back to when OpenGL
 * fails, and the program would then pass without testing anything. So after
 * the first device's Lock, by when the thread has named itself "wined3d_cs",
 * the program looks for a thread of that name in the process and exits with
 * status 4 when there is none.
 *
 * A watchdog thread ends the program with status 3 when it makes no progress
 * for WATCHDOG_SECONDS, which is what a dead command stream thread looks
 * like; a fault ends it with the exception code. Without the acquire loads the
 * x86_64 program (wined3d as ARM64EC code) and the probe it was made from
 * stalled in 11 of 11 runs, and the aarch64 ones in 6 of 6, all but one after
 * at most 4 seconds of commands and that one after 8, each with "Invalid
 * opcode" and a value that looks like the low half of the texture pointer 8
 * bytes into a SetColorKey command. With them, 8 runs of the probe of 30
 * seconds each on x86_64 and 4 on aarch64 ran clean. The i686 probe, whose
 * wined3d runs as x86 code under FEX's hardware TSO, ran clean for 30 seconds
 * twice before and after, so i686 is not run. */

#define COBJMACROS
#include <windows.h>
#include <tlhelp32.h>
#include <ddraw.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#if defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__aarch64__)
#define ARCH "aarch64"
#else
#error "unknown architecture"
#endif

#define SECONDS 10
#define CALLS 150000u
#define WATCHDOG_SECONDS 3

static volatile LONG64 progress;
static volatile LONG devices;

static DWORD WINAPI watchdog(void *arg)
{
    LONG64 last = -1;
    unsigned int idle = 0;

    (void)arg;
    for (;;)
    {
        Sleep(1000);
        if (progress != last)
        {
            last = progress;
            idle = 0;
            continue;
        }
        if (++idle < WATCHDOG_SECONDS)
            continue;
        printf("wine-build smoke test: " ARCH " no progress for %u s on device %ld\n",
                WATCHDOG_SECONDS, devices);
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 3);
    }
}

static IDirectDrawSurface7 *create_surface(IDirectDraw7 *ddraw)
{
    IDirectDrawSurface7 *surface;
    DDSURFACEDESC2 desc;

    memset(&desc, 0, sizeof(desc));
    desc.dwSize = sizeof(desc);
    desc.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
    desc.ddsCaps.dwCaps = DDSCAPS_OFFSCREENPLAIN;
    desc.dwWidth = 64;
    desc.dwHeight = 64;
    if (FAILED(IDirectDraw7_CreateSurface(ddraw, &desc, &surface, NULL)))
        return NULL;
    return surface;
}

/* Whether a thread of this process is named "wined3d_cs", the name
 * wined3d_cs_run() gives the command stream thread. */
static BOOL have_cs_thread(void)
{
    HRESULT (WINAPI *get_description)(HANDLE, WCHAR **);
    DWORD pid = GetCurrentProcessId();
    THREADENTRY32 entry;
    BOOL found = FALSE;
    HANDLE snapshot;

    get_description = (void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    if (!get_description)
    {
        printf("wine-build smoke test: " ARCH " has no GetThreadDescription\n");
        return FALSE;
    }
    if ((snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)) == INVALID_HANDLE_VALUE)
    {
        printf("wine-build smoke test: " ARCH " CreateToolhelp32Snapshot failed, error %lu\n", GetLastError());
        return FALSE;
    }
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more && !found; more = Thread32Next(snapshot, &entry))
    {
        WCHAR *name;
        HANDLE thread;

        if (entry.th32OwnerProcessID != pid
                || !(thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID)))
            continue;
        if (SUCCEEDED(get_description(thread, &name)))
        {
            found = !wcscmp(name, L"wined3d_cs");
            LocalFree(name);
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
    return found;
}

int main(void)
{
    static const unsigned int pauses[4] = {0, 20, 60, 150};
    static const unsigned int fill_masks[3] = {0, 7, 31};
    DWORD start;
    LONG64 calls = 0;
    volatile unsigned int spin;

    setvbuf(stdout, NULL, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));

    start = GetTickCount();
    while (GetTickCount() - start < SECONDS * 1000u)
    {
        unsigned int pause = pauses[devices % 4], fill_mask = fill_masks[(devices / 4) % 3], i;
        IDirectDrawSurface7 *surface, *target;
        DDSURFACEDESC2 desc;
        IDirectDraw7 *ddraw;
        DDCOLORKEY key;
        DDBLTFX fx;
        HRESULT hr;

        if (FAILED(hr = DirectDrawCreateEx(NULL, (void **)&ddraw, &IID_IDirectDraw7, NULL))
                || FAILED(hr = IDirectDraw7_SetCooperativeLevel(ddraw, NULL, DDSCL_NORMAL)))
        {
            printf("wine-build smoke test: " ARCH " could not create a ddraw object, hr %#lx\n", hr);
            return 1;
        }
        if (!(surface = create_surface(ddraw)) || !(target = create_surface(ddraw)))
        {
            printf("wine-build smoke test: " ARCH " could not create a surface\n");
            return 1;
        }

        memset(&fx, 0, sizeof(fx));
        fx.dwSize = sizeof(fx);
        for (i = 0; i < CALLS; ++i)
        {
            key.dwColorSpaceLowValue = key.dwColorSpaceHighValue = i & 0xffff;
            IDirectDrawSurface7_SetColorKey(surface, DDCKEY_SRCBLT, &key);
            if (fill_mask && (i & fill_mask) == fill_mask)
            {
                fx.dwFillColor = i;
                IDirectDrawSurface7_Blt(target, NULL, NULL, NULL, DDBLT_COLORFILL | DDBLT_WAIT, &fx);
            }
            for (spin = 0; spin < pause; ++spin) {}
            ++progress;
        }
        calls += i;

        memset(&desc, 0, sizeof(desc));
        desc.dwSize = sizeof(desc);
        if (FAILED(hr = IDirectDrawSurface7_Lock(target, NULL, &desc, DDLOCK_WAIT | DDLOCK_READONLY, NULL)))
        {
            printf("wine-build smoke test: " ARCH " Lock failed on device %ld, hr %#lx\n", devices, hr);
            return 1;
        }
        IDirectDrawSurface7_Unlock(target, NULL);
        if (!devices && !have_cs_thread())
        {
            printf("wine-build smoke test: " ARCH " wined3d runs without a command stream thread\n");
            return 4;
        }
        IDirectDrawSurface7_Release(target);
        IDirectDrawSurface7_Release(surface);
        IDirectDraw7_Release(ddraw);
        ++progress;
        ++devices;
    }

    printf("wine-build smoke test: " ARCH " wined3d command stream ran %ld devices, %I64d commands\n",
            devices, calls);
    return 0;
}
