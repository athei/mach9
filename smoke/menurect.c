/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that GetMenuItemRect() and MenuItemFromPoint() on
 * a menu bar whose layout was invalidated recompute it, owner-drawn items
 * included, without holding the user lock. The recomputed layout sends
 * WM_MEASUREITEM for the owner-drawn item to the window; win32u asserts in
 * user_check_not_lock() when it sends a message with the lock held, and the
 * process aborts. MPC-HC calls GetMenuItemRect() so on its owner-drawn menu
 * bar at start.
 *
 * Rebuilding the bar's items (RemoveMenu, AppendMenu) invalidates its layout
 * before each call. The window is never shown. The program prints what each
 * call returned, how many WM_MEASUREITEM it got, and how many milliseconds
 * after the process's creation its window existed and its calls were done, in
 * one line, then "menu rect ok", and exits with 0. Wine records the creation
 * time when ntdll's unix side has started the process, so the window time
 * covers the PE loader, DLL attach (with FEX's and wow64's start on x86_64
 * and i686) and the wait for explorer.exe /desktop to start, and the rest of
 * a run's wall time is Wine's start before it records the process creation,
 * and the exit. A failed check prints why and exits with 1. */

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

static int measure_count;

static void fail(const char *what)
{
    printf(PREFIX "menu rect failed: %s\n", what);
    ExitProcess(1);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_MEASUREITEM)
    {
        MEASUREITEMSTRUCT *mis = (MEASUREITEMSTRUCT *)lparam;
        measure_count++;
        mis->itemWidth = 40;
        mis->itemHeight = 16;
        return TRUE;
    }
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

/* milliseconds since the process's creation time */
static unsigned long elapsed_ms(void)
{
    FILETIME created, exited, kernel, user, now;
    ULARGE_INTEGER start, end;

    if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        fail("GetProcessTimes failed");
    GetSystemTimeAsFileTime(&now);
    start.LowPart = created.dwLowDateTime;
    start.HighPart = created.dwHighDateTime;
    end.LowPart = now.dwLowDateTime;
    end.HighPart = now.dwHighDateTime;
    return (unsigned long)((end.QuadPart - start.QuadPart) / 10000);
}

/* rebuild <menu>: replace the bar's items with a string and an owner-drawn
 * item, which leaves its layout invalidated */
static void rebuild(HMENU menu)
{
    while (GetMenuItemCount(menu) > 0) RemoveMenu(menu, 0, MF_BYPOSITION);
    if (!AppendMenuA(menu, MF_STRING, 1, "&File") || !AppendMenuA(menu, MF_OWNERDRAW, 2, NULL))
        fail("AppendMenu failed");
}

int main(void)
{
    int rect_measures, point_measures, item;
    unsigned long window_ms, done_ms;
    WNDCLASSA wc = {0};
    HMENU menu;
    HWND hwnd;
    RECT rect;
    POINT pt;
    BOOL ret;

    setvbuf(stdout, NULL, _IONBF, 0);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "menurect";
    if (!RegisterClassA(&wc)) fail("RegisterClass failed");
    if (!(hwnd = CreateWindowA("menurect", "menurect", WS_OVERLAPPEDWINDOW, 0, 0, 300, 200,
                               NULL, NULL, NULL, NULL)))
        fail("CreateWindow failed");
    window_ms = elapsed_ms();
    if (!(menu = CreateMenu())) fail("CreateMenu failed");
    rebuild(menu);
    if (!SetMenu(hwnd, menu)) fail("SetMenu failed");

    rebuild(menu);
    measure_count = 0;
    ret = GetMenuItemRect(hwnd, menu, 0, &rect);
    rect_measures = measure_count;

    rebuild(menu);
    measure_count = 0;
    pt.x = rect.left + 1;
    pt.y = rect.top + 1;
    item = MenuItemFromPoint(hwnd, menu, pt);
    point_measures = measure_count;
    done_ms = elapsed_ms();

    printf(PREFIX "menu rect: GetMenuItemRect returned %d, (%ld,%ld)-(%ld,%ld), %d WM_MEASUREITEM; "
           "MenuItemFromPoint returned %d, %d WM_MEASUREITEM; window after %lu ms, done after %lu ms\n",
           ret, rect.left, rect.top, rect.right, rect.bottom, rect_measures, item, point_measures,
           window_ms, done_ms);
    if (!ret) fail("GetMenuItemRect failed");
    if (IsRectEmpty(&rect)) fail("GetMenuItemRect returned an empty rect");
    if (!rect_measures) fail("GetMenuItemRect did not measure the owner-drawn item");
    if (item != 0) fail("MenuItemFromPoint did not find the first item");
    if (!point_measures) fail("MenuItemFromPoint did not measure the owner-drawn item");
    DestroyWindow(hwnd);
    printf(PREFIX "menu rect ok\n");
    return 0;
}
