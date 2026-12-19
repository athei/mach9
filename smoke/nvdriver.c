/* The console program bundle-wine.sh runs for x86_64 to test the driver
 * values of the display adapters, which the compatdb key nvext makes those
 * of an NVIDIA GPU. A game that checks the driver against its minimum for
 * NVIDIA reads DriverVersion and ProviderName from the adapter's key under
 * HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-...}. Its argument
 * says whether the run's rule sets nvext ("on") or the process has no rule
 * for it ("off"). Each run starts a new session, whose desktop writes Wine's
 * values when it starts. It reads both values from every subkey of that key:
 *
 *   - once GetDesktopWindow has waited for the desktop: Wine's in either
 *     mode, DriverVersion 35.0.10.1000 (Apple's GPU) and no ProviderName;
 *   - after it loads dxgi.dll: NVIDIA's on, DriverVersion 35.0.15.6094 and
 *     ProviderName NVIDIA, which the dxgi.dll of DXMT and of Mullion writes
 *     when it loads with the extension; Wine's off;
 *   - after ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL), with which
 *     the process rebuilds its display devices, and win32u empties and
 *     writes the key again: NVIDIA's on, which win32u writes for a process
 *     whose rule sets nvext; Wine's off.
 *
 * It loads dxgi.dll itself, not through an import, so the first read comes
 * before it. It prints a line for each read, then "x86_64 nvdriver <mode>
 * ok" when each was as expected, and exits with 1 otherwise. */

#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

#if defined(__x86_64__) && !defined(__arm64ec__)
#define ARCH "x86_64"
#else
#error "the probe is built for x86_64"
#endif

#define CLASS_KEY L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}"
#define WINE_VERSION L"35.0.10.1000"
#define NVIDIA_VERSION L"35.0.15.6094"
#define NVIDIA_PROVIDER L"NVIDIA"

/* Reads DriverVersion and ProviderName from every subkey of the display class
 * key after <step>, prints them, and returns TRUE when there is at least one
 * subkey and each has NVIDIA's values when nvidia is set, Wine's otherwise. */
static BOOL check_values(const char *step, BOOL nvidia)
{
    WCHAR name[256], version[64], provider[64];
    DWORD i, size, adapters = 0;
    BOOL ok = TRUE;
    HKEY key;
    LONG status;

    if ((status = RegOpenKeyExW(HKEY_LOCAL_MACHINE, CLASS_KEY, 0, KEY_READ, &key)))
    {
        printf("wine-build smoke test: %s cannot open the display class key after %s, error %ld\n",
               ARCH, step, status);
        return FALSE;
    }
    for (i = 0;; i++)
    {
        size = ARRAYSIZE(name);
        if (RegEnumKeyExW(key, i, name, &size, NULL, NULL, NULL, NULL)) break;
        adapters++;
        size = sizeof(version);
        if (RegGetValueW(key, name, L"DriverVersion", RRF_RT_REG_SZ, NULL, version, &size))
            wcscpy(version, L"(absent)");
        size = sizeof(provider);
        if (RegGetValueW(key, name, L"ProviderName", RRF_RT_REG_SZ, NULL, provider, &size))
            wcscpy(provider, L"(absent)");
        printf("wine-build smoke test: %s after %s: %ls DriverVersion %ls, ProviderName %ls\n",
               ARCH, step, name, version, provider);
        if (nvidia)
            ok &= !wcscmp(version, NVIDIA_VERSION) && !wcscmp(provider, NVIDIA_PROVIDER);
        else
            ok &= !wcscmp(version, WINE_VERSION) && !wcscmp(provider, L"(absent)");
    }
    RegCloseKey(key);
    if (!adapters)
        printf("wine-build smoke test: %s after %s: the display class key has no adapter\n",
               ARCH, step);
    return ok && adapters;
}

int main(int argc, char **argv)
{
    BOOL on, ok = TRUE;
    LONG ret;

    if (argc != 2 || (strcmp(argv[1], "on") && strcmp(argv[1], "off")))
    {
        printf("usage: nvdriver.exe on|off\n");
        return 2;
    }
    on = !strcmp(argv[1], "on");

    /* Starts the session's desktop and waits until it is idle, after it wrote
     * the display devices; before that the key holds the last session's. */
    GetDesktopWindow();
    ok &= check_values("the desktop started", FALSE);

    if (!LoadLibraryW(L"dxgi.dll"))
    {
        printf("wine-build smoke test: %s cannot load dxgi.dll, error %lu\n", ARCH,
               GetLastError());
        return 1;
    }
    ok &= check_values("loading dxgi.dll", on);

    ret = ChangeDisplaySettingsExW(NULL, NULL, NULL, 0, NULL);
    printf("wine-build smoke test: %s ChangeDisplaySettingsExW(NULL) returns %ld\n", ARCH, ret);
    ok &= ret == DISP_CHANGE_SUCCESSFUL;
    ok &= check_values("the display devices were rebuilt", on);

    if (!ok) return 1;
    printf("wine-build smoke test: %s nvdriver %s ok\n", ARCH, argv[1]);
    return 0;
}
