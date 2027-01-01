/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine, with WINEDEBUG=trace+macdrv, to check that the Mac driver hides the
 * Dock and menu bar once for a window that covers the screen, does not go on
 * showing and hiding them, and leaves the window where the program put it.
 *
 * Hiding them changes the screen for Cocoa, which then moves windows that
 * reach past it, and their child windows along with them. The program shows a
 * framed window that starts in the middle of the desktop and reaches past its
 * right edge by a quarter of its width, and a popup it owns, which then grows
 * to the whole desktop. The popup is a child of the owner's Cocoa window, so
 * it moves too and no longer covers the screen until Wine has put it back. A
 * Mac driver that goes by that place shows the Dock and menu bar again, which
 * moves both windows back, and so on, until the timing ends it by chance.
 *
 * With another monitor the owner can reach onto that one, and Cocoa leaves it
 * there. Then, or when the owner does not stay where the program puts it, the
 * program prints "owned cover: not set up: <why>" and exits with 0.
 *
 * The program does that four times. Each time it prints "owned cover: full
 * screen, window <popup>", pumps its messages for a second, prints "owned
 * cover: leaving" and destroys the popup. Cocoa calls _displayChanged on every
 * window for each change of the Dock and menu bar, so the number of the
 * driver's trace lines with that name for the popup, between the two lines,
 * tells how often they changed; bundle-wine.sh counts them. The two lines go
 * to stderr, like the trace, to keep their order.
 *
 * The driver leaves the Dock and menu bar alone while the program is not the
 * active application. The first time the program therefore prints "owned
 * cover: waits for the activation" once the popup has grown, for
 * smoke/postinput.m, and pumps for two seconds. Unless macOS made it active at
 * its start, the activation then hides the Dock, as on the return to a game
 * from another application, and no window call follows that could put the
 * popup right. If Windows gets the place Cocoa moved the popup to before the
 * driver puts it back, it stays there.
 *
 * Before it destroys a popup, GetWindowRect has to give the whole desktop.
 * At the end it prints "owned cover: done" and exits with 0. A failed call
 * prints why and exits with 1. */

#include <stdio.h>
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
#define ROUNDS 4

static void fail(const char *what)
{
    printf(PREFIX "owned cover failed: %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

/* pump the thread's messages for <ms> milliseconds */
static void pump(DWORD ms)
{
    DWORD start = GetTickCount(), elapsed;
    MSG msg;

    while ((elapsed = GetTickCount() - start) < ms)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, ms - elapsed, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }
}

int main(void)
{
    int width = GetSystemMetrics(SM_CXSCREEN), height = GetSystemMetrics(SM_CYSCREEN), i;
    WNDCLASSA wc = {0};
    HWND owner, popup;
    RECT rect;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (GetSystemMetrics(SM_CMONITORS) > 1)
    {
        printf(PREFIX "owned cover: not set up: %d monitors\n", GetSystemMetrics(SM_CMONITORS));
        return 0;
    }
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "ownedcover";
    if (!RegisterClassA(&wc)) fail("RegisterClass failed");
    if (!(owner = CreateWindowA("ownedcover", "owner", WS_OVERLAPPEDWINDOW | WS_VISIBLE, width / 8, height / 8,
                                width * 3 / 4, height / 2, NULL, NULL, NULL, NULL)))
        fail("CreateWindow failed for the owner");
    pump(300);

    for (i = 0; i < ROUNDS; i++)
    {
        if (!SetWindowPos(owner, 0, width / 2, height / 8, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE))
            fail("SetWindowPos failed for the owner");
        if (!(popup = CreateWindowA("ownedcover", "popup", WS_POPUP | WS_VISIBLE, width / 4, height / 4, width / 4,
                                    height / 4, owner, NULL, NULL, NULL)))
            fail("CreateWindow failed for the popup");
        SetForegroundWindow(popup);
        if (GetForegroundWindow() != popup) fail("the popup is not the foreground window");
        pump(500);
        GetWindowRect(owner, &rect);
        if (rect.right <= width)
        {
            printf(PREFIX "owned cover: not set up: the owner is at (%ld,%ld)-(%ld,%ld) on a desktop of %dx%d\n",
                   rect.left, rect.top, rect.right, rect.bottom, width, height);
            return 0;
        }

        fprintf(stderr, PREFIX "owned cover: full screen, window 0x%x\n", (unsigned int)(UINT_PTR)popup);
        SetWindowPos(popup, HWND_TOP, 0, 0, width, height, 0);
        if (!i) printf(PREFIX "owned cover: waits for the activation\n");
        pump(i ? 1000 : 2000);
        fprintf(stderr, PREFIX "owned cover: leaving\n");
        GetWindowRect(popup, &rect);
        if (rect.left || rect.top || rect.right != width || rect.bottom != height)
        {
            printf(PREFIX "owned cover failed: popup %d is at (%ld,%ld)-(%ld,%ld) on a desktop of %dx%d\n",
                   i, rect.left, rect.top, rect.right, rect.bottom, width, height);
            return 1;
        }
        DestroyWindow(popup);
        pump(300);
    }
    DestroyWindow(owner);
    printf(PREFIX "owned cover: done\n");
    return 0;
}
