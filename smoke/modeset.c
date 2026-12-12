/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine with EmulateModeset off, through a WINE_COMPATDB rule that turns
 * emulate_modeset off for every process, to check that the Mac driver sets
 * the display mode a ChangeDisplaySettingsEx asks for when the display lists
 * two rates under 1 Hz apart at one size.
 *
 * CoreGraphics lists such pairs, 59.94 and 60 Hz or 47.95 and 48 Hz, as
 * separate modes, and the driver lists them as 59 and 60 Hz, or 47 and 48 Hz.
 * A mode set that takes modes within 0.1 Hz for one mode sets the other mode
 * of the pair, or takes it for the one asked for when it is current, and the
 * current settings then read back the other rate.
 *
 * The program lists the rates of the desktop's size and depth. When no two of
 * them are 1 Hz apart, it prints so and exits with 0: a display without such a
 * pair, such as a virtual machine's, does not reach the bug, and the program
 * leaves its mode alone. Otherwise it shows a popup that covers the primary
 * monitor and makes it the foreground window, since the Mac driver sets a mode
 * at once only while the application is active. It then sets each listed rate
 * at the desktop's size, from the highest down, so each lower rate of a pair is
 * set while the higher one is current. Then, for each pair, it sets the lower
 * rate and the higher one again, so the higher rate is set while the lower one
 * is current. After each set, ENUM_CURRENT_SETTINGS has to read back the size
 * and the rate it set. It restores the desktop's mode, which has to read back
 * as at start, prints "mode set done" and exits with 0. A failed call or check
 * prints why, restores the mode and exits with 1. */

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
#define MAX_RATES 64

static void fail(const char *what)
{
    printf(PREFIX "mode set failed: %s (error %lu)\n", what, GetLastError());
    ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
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

/* fail unless the current settings are <width>x<height> at <rate> Hz */
static void check_current(const char *what, DWORD width, DWORD height, DWORD rate)
{
    DEVMODEA current = {.dmSize = sizeof(current)};

    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &current)) fail("EnumDisplaySettings failed");
    printf(PREFIX "mode set: %s %lux%lu at %lu Hz reads %lux%lu at %lu Hz\n", what, width, height, rate,
           current.dmPelsWidth, current.dmPelsHeight, current.dmDisplayFrequency);
    if (current.dmPelsWidth != width || current.dmPelsHeight != height || current.dmDisplayFrequency != rate)
        fail("the current settings are not the mode set");
}

/* set <rate> at the size of <desktop>, and fail unless it reads back */
static void set_rate(const char *what, const DEVMODEA *desktop, DWORD rate)
{
    DEVMODEA mode = {.dmSize = sizeof(mode)};
    LONG ret;

    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    mode.dmPelsWidth = desktop->dmPelsWidth;
    mode.dmPelsHeight = desktop->dmPelsHeight;
    mode.dmDisplayFrequency = rate;
    if ((ret = ChangeDisplaySettingsExA(NULL, &mode, NULL, CDS_FULLSCREEN, NULL)) != DISP_CHANGE_SUCCESSFUL)
    {
        printf(PREFIX "mode set failed: ChangeDisplaySettingsEx to %lu Hz returned %ld\n", rate, ret);
        ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
        ExitProcess(1);
    }
    pump(300);
    check_current(what, desktop->dmPelsWidth, desktop->dmPelsHeight, rate);
}

/* insert <rate> into <rates>, kept in descending order without duplicates */
static void add_rate(DWORD *rates, DWORD *count, DWORD rate)
{
    DWORD i, j;

    for (i = 0; i < *count && rates[i] > rate; i++)
        ;
    if ((i < *count && rates[i] == rate) || *count == MAX_RATES) return;
    for (j = *count; j > i; j--) rates[j] = rates[j - 1];
    rates[i] = rate;
    (*count)++;
}

int main(void)
{
    DEVMODEA mode = {.dmSize = sizeof(mode)}, desktop = {.dmSize = sizeof(desktop)};
    DWORD rates[MAX_RATES], count = 0, i;
    WNDCLASSA wc = {0};
    BOOL pair = FALSE;
    HWND hwnd;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &desktop)) fail("EnumDisplaySettings failed");
    for (i = 0; EnumDisplaySettingsA(NULL, i, &mode); i++)
    {
        if (mode.dmPelsWidth == desktop.dmPelsWidth && mode.dmPelsHeight == desktop.dmPelsHeight &&
            mode.dmBitsPerPel == desktop.dmBitsPerPel)
            add_rate(rates, &count, mode.dmDisplayFrequency);
    }
    printf(PREFIX "mode set: %lux%lu at %lu Hz lists", desktop.dmPelsWidth, desktop.dmPelsHeight,
           desktop.dmDisplayFrequency);
    for (i = 0; i < count; i++)
    {
        printf(" %lu", rates[i]);
        if (i && rates[i - 1] - rates[i] == 1) pair = TRUE;
    }
    printf(" Hz\n");
    if (!pair)
    {
        printf(PREFIX "mode set: no two rates of %lux%lu are 1 Hz apart\n", desktop.dmPelsWidth,
               desktop.dmPelsHeight);
        printf(PREFIX "mode set done\n");
        return 0;
    }

    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "modeset";
    if (!RegisterClassA(&wc)) fail("RegisterClass failed");
    if (!(hwnd = CreateWindowA("modeset", "modeset", WS_POPUP | WS_VISIBLE, 0, 0,
                               GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN),
                               NULL, NULL, NULL, NULL)))
        fail("CreateWindow failed");
    SetForegroundWindow(hwnd);
    UpdateWindow(hwnd);
    if (GetForegroundWindow() != hwnd) fail("the popup is not the foreground window");
    pump(500);

    for (i = 0; i < count; i++)
        set_rate("set", &desktop, rates[i]);
    for (i = 1; i < count; i++)
    {
        if (rates[i - 1] - rates[i] != 1) continue;
        set_rate("pair, set", &desktop, rates[i]);
        set_rate("pair, set", &desktop, rates[i - 1]);
    }

    ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
    pump(300);
    check_current("restored", desktop.dmPelsWidth, desktop.dmPelsHeight, desktop.dmDisplayFrequency);
    DestroyWindow(hwnd);
    printf(PREFIX "mode set done\n");
    return 0;
}
