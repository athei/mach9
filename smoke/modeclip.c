/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine, with EmulateModeset on and WINEDEBUG=trace+cursor, to check that
 * win32u clips the cursor to a fullscreen foreground window after a display
 * mode change without waiting for a mouse button press.
 *
 * A display mode change resets the cursor clip (explorer.exe resizes the
 * desktop window), then posts the fullscreen clip request to the foreground
 * window. In every traced run the reset reached the window's thread first, so
 * the request came within the second after a reset in which win32u otherwise
 * clips nothing, and has to pass that guard; else only the next button press
 * clips.
 *
 * The program shows a popup that covers the primary monitor, makes it the
 * foreground window and pumps its messages for <settle> milliseconds (the
 * first argument): 0 changes the mode at once, as a game does, and 1500 lets
 * the popup get the fullscreen clip of the desktop's mode first. It then
 * changes the mode to 640x480 with CDS_FULLSCREEN, moves the popup onto it,
 * prints "mode set", and pumps messages for 1.5 seconds, past the guard, with
 * no input, then prints "mode clip: foreground", before it sets any clip of
 * its own. The Mac driver's trace has to show a macdrv_ClipCursor line with a
 * rect between these two lines; bundle-wine.sh checks it. GetClipCursor
 * cannot tell, since without a clip it returns the virtual screen, which in
 * the emulated 640x480 mode is the same (0,0)-(640,480).
 *
 * With more than one monitor win32u clips to a fullscreen window only when the
 * GrabFullscreen setting is on, which is off by default. The program then
 * prints how many there are and leaves out the checks of that clip.
 *
 * Under that clip, and again under a ClipCursor to the mode, the program sets
 * the cursor past the top left and the bottom right corner, where the server
 * holds it on the last raw pixel inside the clip, and GetCursorPos has to read
 * it inside (0,0)-(640,480): a raw point maps to the virtual pixel that holds
 * the raw pixel's centre. Each pixel of a row and of a column set with
 * SetCursorPos has to read back as set. The program then restores the mode.
 *
 * It then looks for a listed mode with the width of the desktop's mode and an
 * odd difference in height, or the height and an odd difference in width,
 * such as 1728x1080 on a 1728x1117 display with RetinaMode off (the default).
 * Such a mode scales 1:1 and is centred on the display, so each of its edges
 * falls on half a raw pixel, where rounding the wrong way moves a rect or a
 * point by one pixel. It changes to that mode, moves the popup onto it and
 * pumps messages for 0.3 seconds. The popup's window rect and GetClipCursor
 * have to give the mode's rect, GetClipCursor after a ClipCursor to
 * (100,100)-(300,200) has to give that rect, and under a ClipCursor to the
 * mode the cursor checks above have to pass, row 0 and column 0 included.
 * Without such a mode it prints so and skips this part. The program then
 * restores the mode, prints "mode clip done" and exits with 0. A failed call
 * or check prints why and exits with 1. */

#include <stdio.h>
#include <stdlib.h>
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

/* whether win32u clips the cursor to a fullscreen window by itself */
static BOOL auto_clip;

static void fail(const char *what)
{
    printf(PREFIX "mode clip failed: %s (error %lu)\n", what, GetLastError());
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

/* Under a clip to the mode, <width> by <height>: the cursor set past each
 * corner has to read back inside the clip, right and bottom exclusive, and
 * each pixel on a row and a column has to read back as set. */
static void check_cursor(const char *what, LONG width, LONG height)
{
    static const POINT corners[] = {{-10000, -10000}, {10000, 10000}};
    POINT pt;
    LONG i;

    for (i = 0; i < 2; i++)
    {
        SetCursorPos(corners[i].x, corners[i].y);
        GetCursorPos(&pt);
        printf(PREFIX "mode clip: %s, cursor set to (%ld,%ld) reads (%ld,%ld)\n", what,
               corners[i].x, corners[i].y, pt.x, pt.y);
        if (pt.x < 0 || pt.y < 0 || pt.x >= width || pt.y >= height) fail("the cursor reads outside the clip");
    }
    for (i = 0; i < width + height; i++)
    {
        POINT set = {i < width ? i : width / 2, i < width ? height / 2 : i - width};

        SetCursorPos(set.x, set.y);
        GetCursorPos(&pt);
        if (pt.x != set.x || pt.y != set.y)
        {
            printf(PREFIX "mode clip: %s, cursor set to (%ld,%ld) reads (%ld,%ld)\n", what,
                   set.x, set.y, pt.x, pt.y);
            fail("the cursor reads back elsewhere");
        }
    }
}

/* fail unless <got> is <want> */
static void check_rect(const char *what, const RECT *got, const RECT *want)
{
    printf(PREFIX "mode clip: %s (%ld,%ld)-(%ld,%ld)\n", what, got->left, got->top, got->right, got->bottom);
    if (!EqualRect(got, want)) fail("the rect is not the one set");
}

/* The part in a mode whose edges fall on half a raw pixel; <desktop> is the
 * desktop's mode at start, which is the display's raw size. */
static void check_half_pixel_mode(HWND hwnd, const DEVMODEA *desktop)
{
    DEVMODEA mode = {.dmSize = sizeof(mode)};
    DWORD width = desktop->dmPelsWidth, height = desktop->dmPelsHeight, i;
    BOOL found = FALSE;
    RECT rect, want;
    LONG ret;

    for (i = 0; !found && EnumDisplaySettingsA(NULL, i, &mode); i++)
    {
        found = (mode.dmPelsWidth == width && mode.dmPelsHeight < height && (height - mode.dmPelsHeight) % 2) ||
                (mode.dmPelsHeight == height && mode.dmPelsWidth < width && (width - mode.dmPelsWidth) % 2);
    }
    if (!found)
    {
        printf(PREFIX "mode clip: no mode of %lux%lu starts on half a raw pixel\n", width, height);
        return;
    }

    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    if ((ret = ChangeDisplaySettingsExA(NULL, &mode, NULL, CDS_FULLSCREEN, NULL)) != DISP_CHANGE_SUCCESSFUL)
    {
        printf(PREFIX "mode clip failed: ChangeDisplaySettingsEx to %lux%lu returned %ld\n",
               mode.dmPelsWidth, mode.dmPelsHeight, ret);
        ExitProcess(1);
    }
    SetWindowPos(hwnd, HWND_TOP, 0, 0, mode.dmPelsWidth, mode.dmPelsHeight, 0);
    /* not "mode set": bundle-wine.sh looks for the macdrv_ClipCursor rect of
       the first part after that line */
    printf(PREFIX "mode clip: half pixel mode %lux%lu on %lux%lu\n", mode.dmPelsWidth, mode.dmPelsHeight,
           width, height);
    pump(300);

    SetRect(&want, 0, 0, mode.dmPelsWidth, mode.dmPelsHeight);
    GetWindowRect(hwnd, &rect);
    check_rect("half pixel mode, window rect", &rect, &want);
    if (auto_clip)
    {
        GetClipCursor(&rect);
        check_rect("half pixel mode, GetClipCursor", &rect, &want);
    }
    SetRect(&want, 100, 100, 300, 200);
    if (!ClipCursor(&want)) fail("ClipCursor failed");
    GetClipCursor(&rect);
    check_rect("half pixel mode, ClipCursor (100,100)-(300,200), GetClipCursor", &rect, &want);
    SetRect(&want, 0, 0, mode.dmPelsWidth, mode.dmPelsHeight);
    if (!ClipCursor(&want)) fail("ClipCursor failed");
    GetClipCursor(&rect);
    check_rect("half pixel mode, ClipCursor to the mode, GetClipCursor", &rect, &want);
    check_cursor("half pixel mode", mode.dmPelsWidth, mode.dmPelsHeight);
    ClipCursor(NULL);
    ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
}

int main(int argc, char **argv)
{
    DEVMODEA mode = {.dmSize = sizeof(mode)}, desktop = {.dmSize = sizeof(desktop)};
    WNDCLASSA wc = {0};
    DWORD settle;
    LONG ret;
    HWND hwnd;
    RECT clip;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) fail("usage: modeclip.exe <settle-ms>");
    settle = strtoul(argv[1], NULL, 10);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &desktop)) fail("EnumDisplaySettings failed");
    auto_clip = GetSystemMetrics(SM_CMONITORS) == 1;
    if (!auto_clip) printf(PREFIX "mode clip: %d monitors, no auto clip\n", GetSystemMetrics(SM_CMONITORS));

    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "modeclip";
    if (!RegisterClassA(&wc)) fail("RegisterClass failed");
    if (!(hwnd = CreateWindowA("modeclip", "modeclip", WS_POPUP | WS_VISIBLE, 0, 0,
                               GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                               NULL, NULL, NULL, NULL)))
        fail("CreateWindow failed");
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);
    if (GetForegroundWindow() != hwnd) fail("the popup is not the foreground window");
    pump(settle);

    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    mode.dmPelsWidth = 640;
    mode.dmPelsHeight = 480;
    if ((ret = ChangeDisplaySettingsExA(NULL, &mode, NULL, CDS_FULLSCREEN, NULL)) != DISP_CHANGE_SUCCESSFUL)
    {
        printf(PREFIX "mode clip failed: ChangeDisplaySettingsEx returned %ld\n", ret);
        return 1;
    }
    SetWindowPos(hwnd, HWND_TOP, 0, 0, 640, 480, 0);
    printf(PREFIX "mode set: settled %lu ms\n", settle);
    pump(1500);

    GetClipCursor(&clip);
    printf(PREFIX "mode clip: foreground %d, GetClipCursor (%ld,%ld)-(%ld,%ld)\n",
           GetForegroundWindow() == hwnd, clip.left, clip.top, clip.right, clip.bottom);
    if (auto_clip) check_cursor("auto clip", 640, 480);
    SetRect(&clip, 0, 0, 640, 480);
    if (!ClipCursor(&clip)) fail("ClipCursor failed");
    check_cursor("ClipCursor", 640, 480);
    ClipCursor(NULL);
    ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);

    check_half_pixel_mode(hwnd, &desktop);
    DestroyWindow(hwnd);
    printf(PREFIX "mode clip done\n");
    return 0;
}
