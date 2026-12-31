/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine to check that win32u follows a change of the main display. win32u keeps
 * a registry link per source index to the key of the display that has the
 * index, and in that key the display's current and physical modes with their
 * positions. When the main display is unplugged, the display that is left
 * becomes source 0: the link has to move to its key, and the position it had
 * beside the old display has to go. win32u used to write the new target into
 * the old display's key, and programs then saw one 1024x768 monitor. With the
 * link right, the monitor stayed at its old position, away from the origin.
 *
 * The program makes the registry look as it does then: it points the link of
 * source 0 at an empty key, which stands for the old display, and moves the
 * positions of the real one to the right by its width. A new process finds no
 * modes behind the link and makes win32u write the sources again, so the
 * program starts itself for that. ChangeDisplaySettingsEx would not do: it
 * moves the primary display to the origin itself. This runs three times:
 *
 * - The link has to lead to its first target again, and EnumDisplayMonitors has
 *   to give the monitors it gave at the start.
 * - The same with a 640x480 mode set, which has to stay, at the origin.
 * - Only the current position is moved, the physical one is still the host's.
 *   Nothing changed on the host then, so the position has to stay, as one that
 *   a program chose for a second display has to.
 *
 * Last, it writes a current mode into a new key beside the one of the real
 * display, as an emulated mode on a display that was unplugged leaves it, and
 * resets the modes with ChangeDisplaySettingsEx. The mode has to be gone, or the
 * display would come back with it.
 *
 * It exits with 0 and prints "source link: done" when all of that holds, and
 * with 1 otherwise, saying why. On every way out it puts back the link and the
 * modes it changed and deletes the keys it made; only a crash or the time limit
 * leaves them, in volatile keys that go away with the wineserver. It needs
 * emulate_modeset, whose built-in rule is on, for the physical mode and so that
 * the display's own mode stays. The architecture does not matter: the code is
 * on the unix side. */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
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

#define PREFIX "wine-build smoke test: " ARCH " source link: "

#define MACHINE L"\\Registry\\Machine\\"
#define CONFIG L"System\\CurrentControlSet\\Hardware Profiles\\Current\\"

struct monitors
{
    int count;
    RECT rects[16];
};

/* A mode as win32u stores it: a DEVMODEW from dmFields on. */
struct stored_mode
{
    const WCHAR *name;
    BYTE data[sizeof(DEVMODEW)];
    DWORD size;
};

static const WCHAR link_value[] = L"SymbolicLinkValue";

/* What cleanup() puts back. */
static WCHAR link_path[MAX_PATH], stale_path[MAX_PATH], absent_path[MAX_PATH], target[MAX_PATH];
static DWORD target_size;
static HKEY source_key;
static struct stored_mode current = {.name = L"Current"}, physical = {.name = L"Physical"};
static BOOL stale_created, absent_created, link_changed, modes_changed, mode_set;

static LONG write_link(const WCHAR *to, DWORD size)
{
    HKEY key;
    LONG err;

    if ((err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, link_path, REG_OPTION_OPEN_LINK, KEY_SET_VALUE, &key))) return err;
    err = RegSetValueExW(key, link_value, 0, REG_LINK, (const BYTE *)to, size);
    RegCloseKey(key);
    return err;
}

static LONG write_mode(const struct stored_mode *mode)
{
    return RegSetValueExW(source_key, mode->name, 0, REG_BINARY, mode->data, mode->size);
}

static BOOL cleanup(void)
{
    BOOL ok = TRUE;
    LONG err;

    if (link_changed && (err = write_link(target, target_size)))
    {
        printf(PREFIX "failed: putting the link back (error %ld)\n", err);
        ok = FALSE;
    }
    if (modes_changed && ((err = write_mode(&current)) || (err = write_mode(&physical))))
    {
        printf(PREFIX "failed: putting the modes back (error %ld)\n", err);
        ok = FALSE;
    }
    /* Also makes win32u write the sources again, from what was put back. */
    if ((link_changed || modes_changed || mode_set) && (err = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL)))
    {
        printf(PREFIX "failed: ChangeDisplaySettingsExW returned %ld for the reset\n", err);
        ok = FALSE;
    }
    if (stale_created && (err = RegDeleteKeyW(HKEY_LOCAL_MACHINE, stale_path)))
    {
        printf(PREFIX "failed: deleting the empty key (error %ld)\n", err);
        ok = FALSE;
    }
    if (absent_created && (err = RegDeleteKeyW(HKEY_LOCAL_MACHINE, absent_path)))
    {
        printf(PREFIX "failed: deleting the absent display's key (error %ld)\n", err);
        ok = FALSE;
    }
    return ok;
}

static void fail(const char *what, LONG err)
{
    printf(PREFIX "failed: %s (error %ld)\n", what, err);
    cleanup();
    ExitProcess(1);
}

static BOOL CALLBACK add_monitor(HMONITOR monitor, HDC dc, RECT *rect, LPARAM param)
{
    struct monitors *monitors = (struct monitors *)param;

    if (monitors->count < 16) monitors->rects[monitors->count++] = *rect;
    return TRUE;
}

static void read_monitors(const char *what, struct monitors *monitors)
{
    int i;

    memset(monitors, 0, sizeof(*monitors));
    if (!EnumDisplayMonitors(NULL, NULL, add_monitor, (LPARAM)monitors)) fail("EnumDisplayMonitors", GetLastError());
    printf(PREFIX "monitors %s:", what);
    for (i = 0; i < monitors->count; i++)
        printf(" (%ld,%ld)-(%ld,%ld)", monitors->rects[i].left, monitors->rects[i].top,
               monitors->rects[i].right, monitors->rects[i].bottom);
    printf("\n");
}

/* The target of the link, in bytes without a terminating null. */
static DWORD read_link(WCHAR *to, DWORD size)
{
    DWORD type;
    HKEY key;
    LONG err;

    if ((err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, link_path, REG_OPTION_OPEN_LINK, KEY_QUERY_VALUE, &key)))
        fail("opening the link", err);
    err = RegQueryValueExW(key, link_value, NULL, &type, (BYTE *)to, &size);
    RegCloseKey(key);
    if (err) fail("reading the link", err);
    if (type != REG_LINK) fail("the link's value has another type", type);
    return size;
}

static void read_mode(struct stored_mode *mode)
{
    LONG err;

    mode->size = sizeof(mode->data);
    if ((err = RegQueryValueExW(source_key, mode->name, NULL, NULL, mode->data, &mode->size)))
        fail("reading a stored mode", err);
    if (mode->size < offsetof(DEVMODEW, dmPosition) - offsetof(DEVMODEW, dmFields) + sizeof(POINTL))
        fail("a stored mode is too short", mode->size);
}

static void move_mode(const struct stored_mode *mode, LONG x)
{
    struct stored_mode moved = *mode;
    POINTL position = {x, 0};
    LONG err;

    memcpy(moved.data + offsetof(DEVMODEW, dmPosition) - offsetof(DEVMODEW, dmFields), &position, sizeof(position));
    if ((err = write_mode(&moved))) fail("moving a stored mode", err);
}

/* Has a new process enumerate the monitors, which writes the sources again. */
static void refresh(void)
{
    WCHAR path[MAX_PATH], command[MAX_PATH + 16];
    STARTUPINFOW startup = {.cb = sizeof(startup)};
    PROCESS_INFORMATION info;
    DWORD code = ~0u;

    if (!GetModuleFileNameW(NULL, path, MAX_PATH)) fail("GetModuleFileNameW", GetLastError());
    swprintf(command, MAX_PATH + 16, L"\"%ls\" refresh", path);
    if (!CreateProcessW(path, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &info))
        fail("starting the second process", GetLastError());
    WaitForSingleObject(info.hProcess, INFINITE);
    GetExitCodeProcess(info.hProcess, &code);
    CloseHandle(info.hThread);
    CloseHandle(info.hProcess);
    if (code) fail("the second process exited with an error", code);
}

/* Points the link at the empty key, moves the current position to the right by
 * dx, the physical one too unless only_current, has the sources written again
 * and compares the monitors with the expected ones. */
static BOOL check(const char *what, LONG dx, BOOL only_current, const struct monitors *expected)
{
    WCHAR stale_target[MAX_PATH], now[MAX_PATH];
    struct monitors after;
    BOOL ok = TRUE;
    DWORD size;
    LONG err;

    read_mode(&current);
    read_mode(&physical);
    modes_changed = link_changed = TRUE;
    move_mode(&current, dx);
    if (!only_current) move_mode(&physical, dx);
    swprintf(stale_target, MAX_PATH, MACHINE L"%ls", stale_path);
    if ((err = write_link(stale_target, wcslen(stale_target) * sizeof(WCHAR))))
        fail("pointing the link at the empty key", err);

    refresh();
    size = read_link(now, sizeof(now));
    if (size != target_size || memcmp(now, target, size))
    {
        printf(PREFIX "failed: the link still leads to %.*ls\n", (int)(size / sizeof(WCHAR)), now);
        ok = FALSE;
    }
    read_monitors(what, &after);
    if (after.count != expected->count || memcmp(after.rects, expected->rects, after.count * sizeof(RECT)))
    {
        printf(PREFIX "failed: these are not the monitors expected %s\n", what);
        ok = FALSE;
    }
    return ok;
}

/* Whether a reset drops the current mode of a display that is not attached. */
static BOOL check_absent(void)
{
    WCHAR *end;
    HKEY key;
    LONG err;

    wcscpy(absent_path, target + wcslen(MACHINE));
    if (!(end = wcsrchr(absent_path, '\\'))) fail("no parent key of the source's key", 0);
    wcscpy(end, L"\\SmokeAbsent");
    if ((err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, absent_path, 0, NULL, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, NULL,
                               &key, NULL)))
        fail("creating the absent display's key", err);
    absent_created = TRUE;
    if ((err = RegSetValueExW(key, current.name, 0, REG_BINARY, current.data, current.size)))
        fail("writing the absent display's mode", err);
    if ((err = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL))) fail("resetting the modes", err);
    err = RegQueryValueExW(key, current.name, NULL, NULL, NULL, NULL);
    RegCloseKey(key);
    if (err == ERROR_FILE_NOT_FOUND)
    {
        printf(PREFIX "the reset dropped the mode of an absent display\n");
        return TRUE;
    }
    printf(PREFIX "failed: the reset left the mode of an absent display (error %ld)\n", err);
    return FALSE;
}

int main(int argc, char **argv)
{
    WCHAR device[MAX_PATH], *end;
    struct monitors start, expected;
    DEVMODEW mode = {.dmSize = sizeof(mode)};
    BOOL ok;
    DWORD size;
    LONG err, width;
    HKEY key;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1)
    {
        memset(&start, 0, sizeof(start));
        return !EnumDisplayMonitors(NULL, NULL, add_monitor, (LPARAM)&start);
    }

    read_monitors("at start", &start);
    if (!start.count) fail("no monitor", 0);

    size = sizeof(device) - sizeof(WCHAR);
    memset(device, 0, sizeof(device));
    if ((err = RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\VIDEO", L"\\Device\\Video0", RRF_RT_REG_SZ,
                            NULL, device, &size)))
        fail("reading \\Device\\Video0", err);
    if (_wcsnicmp(device, MACHINE, wcslen(MACHINE))) fail("\\Device\\Video0 is not below HKLM", 0);

    swprintf(link_path, MAX_PATH, CONFIG L"%ls", device + wcslen(MACHINE));
    target_size = read_link(target, sizeof(target) - sizeof(WCHAR));
    if (_wcsnicmp(target, MACHINE, wcslen(MACHINE))) fail("the link's target is not below HKLM", 0);
    if ((err = RegOpenKeyExW(HKEY_LOCAL_MACHINE, target + wcslen(MACHINE), 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
                             &source_key)))
        fail("opening the source's key", err);

    wcscpy(stale_path, link_path);
    if (!(end = wcsrchr(stale_path, '\\'))) fail("no parent key of the link", 0);
    wcscpy(end, L"\\SmokeStale");
    if ((err = RegCreateKeyExW(HKEY_LOCAL_MACHINE, stale_path, 0, NULL, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, NULL,
                               &key, NULL)))
        fail("creating the empty key", err);
    RegCloseKey(key);
    stale_created = TRUE;

    width = GetSystemMetrics(SM_CXSCREEN);
    ok = check("after a change of the main display", width, FALSE, &start);

    /* The rest needs the first step to have worked, and only one display:
     * the others move with the size and the position of this one. */
    if (ok && start.count == 1)
    {
        mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        mode.dmPelsWidth = 640;
        mode.dmPelsHeight = 480;
        mode_set = TRUE;
        if ((err = ChangeDisplaySettingsExW(NULL, &mode, NULL, 0, NULL))) fail("setting 640x480", err);
        expected.count = 1;
        SetRect(&expected.rects[0], 0, 0, 640, 480);
        ok = check("after one with 640x480 set", width, FALSE, &expected);

        if ((err = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL))) fail("resetting the mode", err);
        mode_set = FALSE;
        expected = start;
        OffsetRect(&expected.rects[0], width, 0);
        if (!check("after no change on the host", width, TRUE, &expected)) ok = FALSE;
    }
    if (!check_absent()) ok = FALSE;

    if (!cleanup()) ok = FALSE;
    read_monitors("at the end", &expected);
    if (expected.count != start.count || memcmp(expected.rects, start.rects, start.count * sizeof(RECT)))
    {
        printf(PREFIX "failed: the monitors are not those of the start\n");
        ok = FALSE;
    }
    if (!ok) return 1;
    printf(PREFIX "done\n");
    return 0;
}
