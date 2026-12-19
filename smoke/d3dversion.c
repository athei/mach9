/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check the version resource a program reads from each
 * DLL named on its command line in the prefix's system directory, which
 * WoW64 redirects to syswow64 for i686: the file version 5.3.1.904 and the
 * ProductName of the implementation the argument names. A program that
 * checks the DirectX version through file versions, as the DirectX SDK's
 * GetDXVersion does, reads them so.
 *
 * Each argument is <dll>=<impl>. For mtld3d the ProductName must be
 * "mtld3d"; for wined3d it must start with "Wine ", Wine's PACKAGE_STRING,
 * which its version resources carry as VER_PRODUCTNAME_STR.
 *
 * The file there is a placeholder, but GetFileVersionInfo does not read it:
 * it maps the file as an image, and Wine maps the builtin of the same name
 * from the DLL path in its place, which compatdb.so starts with the
 * process's Direct3D trees. Wine's own d3d9.dll and d3d8.dll carry the same
 * file version (VER_PRODUCTVERSION in their Makefile.in), so only the
 * ProductName shows which tree answered.
 *
 * The program prints one line per DLL with what it read, then
 * "d3d version ok", and exits with 0. A failed check prints why and exits
 * with 1. It never loads the DLLs. */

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

#define WANT_VERSION_MS MAKELONG(3, 5)
#define WANT_VERSION_LS MAKELONG(904, 1)
#define MTLD3D_PRODUCT "mtld3d"
#define WINE_PRODUCT_PREFIX "Wine "

static void fail(const char *name, const char *what)
{
    printf(PREFIX "d3d version failed: %s %s\n", name, what);
    ExitProcess(1);
}

/* check_version <name> <impl>: read the version resource of <name> in the
 * system directory, print its file version and ProductName, and fail unless
 * they are the ones the DLLs of <impl>, mtld3d or wined3d, carry */
static void check_version(const char *name, const char *impl)
{
    struct { WORD lang, codepage; } *trans;
    VS_FIXEDFILEINFO *info;
    char path[MAX_PATH], key[64];
    char *product;
    DWORD size, dummy;
    UINT len;
    void *data;

    if (strcmp(impl, "mtld3d") && strcmp(impl, "wined3d")) fail(name, "names no implementation, mtld3d or wined3d");
    if (!GetSystemDirectoryA(path, MAX_PATH - 32)) fail(name, "has no system directory");
    strcat(path, "\\");
    strcat(path, name);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) fail(name, "is not in the system directory");
    if (!(size = GetFileVersionInfoSizeA(path, &dummy))) fail(name, "has no version resource");
    if (!(data = malloc(size))) fail(name, "could not get memory for its version resource");
    if (!GetFileVersionInfoA(path, 0, size, data)) fail(name, "version resource cannot be read");
    if (!VerQueryValueA(data, "\\", (void **)&info, &len) || len < sizeof(*info))
        fail(name, "version resource has no fixed part");
    if (!VerQueryValueA(data, "\\VarFileInfo\\Translation", (void **)&trans, &len) || len < sizeof(*trans))
        fail(name, "version resource has no translation");
    snprintf(key, sizeof(key), "\\StringFileInfo\\%04x%04x\\ProductName", trans->lang, trans->codepage);
    if (!VerQueryValueA(data, key, (void **)&product, &len) || !len) fail(name, "version resource has no ProductName");
    printf(PREFIX "d3d version: %s %s, file version %lu.%lu.%lu.%lu, ProductName \"%s\"\n", name, path,
           info->dwFileVersionMS >> 16, info->dwFileVersionMS & 0xffff,
           info->dwFileVersionLS >> 16, info->dwFileVersionLS & 0xffff, product);
    if (info->dwFileVersionMS != WANT_VERSION_MS || info->dwFileVersionLS != WANT_VERSION_LS)
        fail(name, "file version is not 5.3.1.904");
    if (!strcmp(impl, "mtld3d"))
    {
        if (strcmp(product, MTLD3D_PRODUCT)) fail(name, "ProductName is not \"" MTLD3D_PRODUCT "\"");
    }
    else if (strncmp(product, WINE_PRODUCT_PREFIX, strlen(WINE_PRODUCT_PREFIX)))
        fail(name, "ProductName does not start with \"" WINE_PRODUCT_PREFIX "\"");
    free(data);
}

int main(int argc, char **argv)
{
    char *impl;
    int i;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) fail("d3dversion.exe", "needs the DLLs to read, each as <dll>=<impl>");
    for (i = 1; i < argc; i++)
    {
        if (!(impl = strchr(argv[i], '='))) fail(argv[i], "is not <dll>=<impl>");
        *impl++ = 0;
        check_version(argv[i], impl);
    }
    printf(PREFIX "d3d version ok\n");
    return 0;
}
