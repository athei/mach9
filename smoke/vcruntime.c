/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that vcruntime140.dll in the prefix's system
 * directory has a version resource with the file version of msvcp140.dll
 * there. Installers read that version and ask for Microsoft's runtime when it
 * is missing or lower than they need.
 *
 * The system directory is the one of the program's architecture (syswow64
 * for i686), where wineboot put the prefix's copies of the builtins. The
 * program prints both versions in one line, then "vcruntime version ok", and
 * exits with 0. A failed check prints why and exits with 1. */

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

#define PREFIX "wine-build smoke test: " ARCH " "

static void fail(const char *what, const char *name)
{
    printf(PREFIX "vcruntime version failed: %s %s\n", name, what);
    ExitProcess(1);
}

/* file_version <name> <ms> <ls>: the file version of <name> in the system
 * directory, from the fixed part of its version resource */
static void file_version(const char *name, DWORD *ms, DWORD *ls)
{
    VS_FIXEDFILEINFO *info;
    char path[MAX_PATH];
    DWORD size, dummy;
    UINT len;
    void *data;

    if (!GetSystemDirectoryA(path, MAX_PATH - 32)) fail("has no system directory", name);
    strcat(path, "\\");
    strcat(path, name);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) fail("is not in the system directory", name);
    if (!(size = GetFileVersionInfoSizeA(path, &dummy))) fail("has no version resource", name);
    if (!(data = malloc(size))) fail("could not get memory for its version resource", name);
    if (!GetFileVersionInfoA(path, 0, size, data)) fail("version resource cannot be read", name);
    if (!VerQueryValueA(data, "\\", (void **)&info, &len) || len < sizeof(*info))
        fail("version resource has no fixed part", name);
    *ms = info->dwFileVersionMS;
    *ls = info->dwFileVersionLS;
    free(data);
}

int main(void)
{
    DWORD vc_ms, vc_ls, cp_ms, cp_ls;

    setvbuf(stdout, NULL, _IONBF, 0);
    file_version("msvcp140.dll", &cp_ms, &cp_ls);
    file_version("vcruntime140.dll", &vc_ms, &vc_ls);
    printf(PREFIX "vcruntime version: vcruntime140.dll %lu.%lu.%lu.%lu, msvcp140.dll %lu.%lu.%lu.%lu\n",
           vc_ms >> 16, vc_ms & 0xffff, vc_ls >> 16, vc_ls & 0xffff,
           cp_ms >> 16, cp_ms & 0xffff, cp_ls >> 16, cp_ls & 0xffff);
    if (vc_ms != cp_ms || vc_ls != cp_ls) fail("file version is not the one of msvcp140.dll", "vcruntime140.dll");
    printf(PREFIX "vcruntime version ok\n");
    return 0;
}
