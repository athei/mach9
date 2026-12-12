/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine, in a persistent wineserver, before and after smoke/hostmode.c changes
 * the Mac's display mode while no Wine process runs, to check that a desktop
 * started in that wineserver sees the display as it is now and not as the
 * wineserver last saw it.
 *
 * It prints one line, "desktop mode <w>x<h>, primary monitor (<l>,<t>)-(<r>,<b>),
 * explorer <pid>": the primary display's current mode from
 * EnumDisplaySettingsW and the primary monitor's rect, DPI aware, which with
 * RetinaMode off (the default) are in the display's points, and the process
 * id of the explorer.exe that owns the desktop window, which tells whether a
 * run got a new desktop. It exits with 0, or with 1 when a call fails. The
 * architecture does not matter: the display code is on the unix side. */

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

int main(void)
{
    DEVMODEW mode = {.dmSize = sizeof(mode)};
    MONITORINFO info = {.cbSize = sizeof(info)};
    POINT origin = {0, 0};
    DWORD explorer = 0;
    HMONITOR monitor;

    SetProcessDPIAware();
    GetWindowThreadProcessId(GetDesktopWindow(), &explorer);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode))
    {
        printf(PREFIX "desktop mode failed: EnumDisplaySettingsW (error %lu), explorer %lu\n", GetLastError(),
               explorer);
        return 1;
    }
    if (!(monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY)) || !GetMonitorInfoW(monitor, &info))
    {
        printf(PREFIX "desktop mode failed: GetMonitorInfoW (error %lu), explorer %lu\n", GetLastError(), explorer);
        return 1;
    }
    printf(PREFIX "desktop mode %lux%lu, primary monitor (%ld,%ld)-(%ld,%ld), explorer %lu\n", mode.dmPelsWidth,
           mode.dmPelsHeight, info.rcMonitor.left, info.rcMonitor.top, info.rcMonitor.right, info.rcMonitor.bottom,
           explorer);
    return 0;
}
