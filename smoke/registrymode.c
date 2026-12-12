/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine while smoke/hostmode.c changes the Mac's display mode, to check that
 * win32u takes a change of the host's mode that no Windows program made for a
 * change of the user's desktop mode: the registry mode
 * (ENUM_REGISTRY_SETTINGS), which ChangeDisplaySettingsEx with no mode returns
 * to, has to read the new mode, and so has the current mode
 * (ENUM_CURRENT_SETTINGS) unless a program's mode is in place. A wineserver
 * that outlived such a change used to keep the mode it first saw as the
 * registry mode, and with EmulateModeset on as the current mode too.
 *
 *   registrymode follow <count>  print the modes at start, then once for each
 *                                of <count> changes
 *   registrymode fullscreen      set the largest smaller mode at the current
 *                                rate and depth with CDS_FULLSCREEN and print
 *                                the modes, print them for one change, reset
 *                                with ChangeDisplaySettingsEx(NULL) and print
 *                                them, then print them for one more change
 *
 * Each line gives the primary display's modes as "current <mode>, registry
 * <mode>", a mode being <width>x<height>@<hz>, after "registry mode: " and one
 * of "start", "app mode", "change <n>" and "reset". A change is the first
 * read in which either mode differs from the last line's, printed once both
 * stayed the same for half a second, or after 3 seconds. Without one within 5
 * seconds the program prints "change <n> missing:" with the modes and exits
 * with 1. It prints "registry mode: done" and exits with 0 at the end, and
 * exits with 1 after a failed call, saying why. The caller compares the modes
 * with the ones the host was set to. The architecture does not matter: the
 * display code is on the unix side. */

#include <stdio.h>
#include <stdlib.h>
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

#define PREFIX "wine-build smoke test: " ARCH " registry mode: "

struct modes
{
    DEVMODEW current;
    DEVMODEW registry;
};

static void fail(const char *what)
{
    printf(PREFIX "failed: %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

static void read_modes(struct modes *modes)
{
    memset(modes, 0, sizeof(*modes));
    modes->current.dmSize = sizeof(modes->current);
    modes->registry.dmSize = sizeof(modes->registry);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &modes->current))
        fail("EnumDisplaySettingsW(ENUM_CURRENT_SETTINGS)");
    if (!EnumDisplaySettingsW(NULL, ENUM_REGISTRY_SETTINGS, &modes->registry))
        fail("EnumDisplaySettingsW(ENUM_REGISTRY_SETTINGS)");
}

static BOOL same_mode(const DEVMODEW *a, const DEVMODEW *b)
{
    return a->dmPelsWidth == b->dmPelsWidth && a->dmPelsHeight == b->dmPelsHeight &&
           a->dmDisplayFrequency == b->dmDisplayFrequency;
}

static BOOL same_modes(const struct modes *a, const struct modes *b)
{
    return same_mode(&a->current, &b->current) && same_mode(&a->registry, &b->registry);
}

static void print_modes(const char *what, const struct modes *modes)
{
    printf(PREFIX "%s current %lux%lu@%lu, registry %lux%lu@%lu\n", what, modes->current.dmPelsWidth,
           modes->current.dmPelsHeight, modes->current.dmDisplayFrequency, modes->registry.dmPelsWidth,
           modes->registry.dmPelsHeight, modes->registry.dmDisplayFrequency);
}

/* Wait for the modes to differ from *last, print them as change <n> once they
 * settled, and store them in *last. */
static void follow(int n, struct modes *last)
{
    struct modes now, seen;
    DWORD start = GetTickCount(), changed, stable;
    char what[32];

    for (;;)
    {
        read_modes(&now);
        if (!same_modes(&now, last)) break;
        if (GetTickCount() - start > 5000)
        {
            snprintf(what, sizeof(what), "change %d missing:", n);
            print_modes(what, &now);
            ExitProcess(1);
        }
        Sleep(50);
    }
    seen = now;
    changed = stable = GetTickCount();
    while (GetTickCount() - stable < 500 && GetTickCount() - changed < 3000)
    {
        Sleep(50);
        read_modes(&now);
        if (same_modes(&now, &seen)) continue;
        seen = now;
        stable = GetTickCount();
    }
    snprintf(what, sizeof(what), "change %d", n);
    print_modes(what, &seen);
    *last = seen;
}

static void fullscreen(void)
{
    DEVMODEW mode = {.dmSize = sizeof(mode)}, best = {.dmSize = sizeof(best)};
    struct modes start, last;
    DWORD i;
    LONG ret;

    read_modes(&start);
    print_modes("start", &start);
    for (i = 0; EnumDisplaySettingsW(NULL, i, &mode); i++)
    {
        if (mode.dmBitsPerPel != start.current.dmBitsPerPel ||
            mode.dmDisplayFrequency != start.current.dmDisplayFrequency)
            continue;
        if (mode.dmPelsWidth >= start.current.dmPelsWidth || mode.dmPelsHeight >= start.current.dmPelsHeight)
            continue;
        if (mode.dmPelsWidth * mode.dmPelsHeight > best.dmPelsWidth * best.dmPelsHeight) best = mode;
    }
    if (!best.dmPelsWidth) fail("no smaller mode at the current rate and depth");
    best.dmFields = DM_BITSPERPEL | DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY;
    if ((ret = ChangeDisplaySettingsExW(NULL, &best, NULL, CDS_FULLSCREEN, NULL)) != DISP_CHANGE_SUCCESSFUL)
    {
        printf(PREFIX "failed: ChangeDisplaySettingsExW to %lux%lu@%lu returned %ld\n", best.dmPelsWidth,
               best.dmPelsHeight, best.dmDisplayFrequency, ret);
        ExitProcess(1);
    }
    read_modes(&last);
    print_modes("app mode", &last);
    if (!same_mode(&last.current, &best)) fail("the current mode is not the one set");
    if (!same_mode(&last.registry, &start.registry)) fail("the registry mode changed with the mode set");
    follow(1, &last);
    if ((ret = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL)) != DISP_CHANGE_SUCCESSFUL)
    {
        printf(PREFIX "failed: ChangeDisplaySettingsExW(NULL) returned %ld\n", ret);
        ExitProcess(1);
    }
    read_modes(&last);
    print_modes("reset", &last);
    follow(2, &last);
}

int main(int argc, char **argv)
{
    struct modes last;
    int i, count;

    setvbuf(stdout, NULL, _IONBF, 0);
    /* Start the desktop: its process gets the host's display changes. */
    GetDesktopWindow();
    if (argc == 3 && !strcmp(argv[1], "follow") && (count = atoi(argv[2])) > 0)
    {
        read_modes(&last);
        print_modes("start", &last);
        for (i = 1; i <= count; i++) follow(i, &last);
    }
    else if (argc == 2 && !strcmp(argv[1], "fullscreen"))
        fullscreen();
    else
    {
        printf(PREFIX "usage: registrymode follow <count> | fullscreen\n");
        return 2;
    }
    printf(PREFIX "done\n");
    return 0;
}
