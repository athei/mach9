/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that a program can host the .NET Framework
 * runtime, which the bundle's Wine Mono provides. Installers and launchers
 * host it to run managed code, as the custom actions of an installer built
 * with the WiX Toolset do. Without a runtime, CorBindToRuntimeEx and
 * ICLRRuntimeInfo::GetInterface fail with CLR_E_SHIM_RUNTIME (0x80131700).
 *
 * It starts the runtime both ways a host can: through CorBindToRuntimeEx
 * and ICorRuntimeHost, the .NET 1 to 3.5 API, and through CLRCreateInstance,
 * ICLRMetaHost and ICLRRuntimeHost, the .NET 4 API. Each Start creates the
 * default application domain, which loads the runtime and its corlib.
 *
 * The runtime starts from the bundle alone, but installers look for the
 * .NET Framework in the registry first: the Release value of the NDP v4 Full
 * key, which the support package of Wine Mono writes when wineboot registers
 * mscoree. The program reads it in the registry view of its arch.
 *
 * The program prints the result of every call, then "clr host ok", and exits
 * with 0. A failed call prints why and exits with 1. mscoree.dll is loaded
 * by name, as a host does, so the program does not need its import library,
 * which llvm-mingw lacks. */

#define COBJMACROS
#include <stdio.h>
#include <windows.h>
#include <mscoree.h>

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

/* The .NET 4 hosting interfaces, which llvm-mingw has no metahost.h for, as
 * far as this program calls them. */
typedef struct ICLRMetaHost ICLRMetaHost;
typedef struct ICLRRuntimeInfo ICLRRuntimeInfo;

struct ICLRMetaHostVtbl
{
    HRESULT (WINAPI *QueryInterface)(ICLRMetaHost *, REFIID, void **);
    ULONG (WINAPI *AddRef)(ICLRMetaHost *);
    ULONG (WINAPI *Release)(ICLRMetaHost *);
    HRESULT (WINAPI *GetRuntime)(ICLRMetaHost *, const WCHAR *, REFIID, void **);
};

struct ICLRMetaHost
{
    const struct ICLRMetaHostVtbl *lpVtbl;
};

struct ICLRRuntimeInfoVtbl
{
    HRESULT (WINAPI *QueryInterface)(ICLRRuntimeInfo *, REFIID, void **);
    ULONG (WINAPI *AddRef)(ICLRRuntimeInfo *);
    ULONG (WINAPI *Release)(ICLRRuntimeInfo *);
    void *GetVersionString;
    void *GetRuntimeDirectory;
    void *IsLoaded;
    void *LoadErrorString;
    void *LoadLibrary;
    void *GetProcAddress;
    HRESULT (WINAPI *GetInterface)(ICLRRuntimeInfo *, REFCLSID, REFIID, void **);
};

struct ICLRRuntimeInfo
{
    const struct ICLRRuntimeInfoVtbl *lpVtbl;
};

static const GUID clsid_cor_runtime_host =
    {0xcb2f6723, 0xab3a, 0x11d2, {0x9c, 0x40, 0x00, 0xc0, 0x4f, 0xa3, 0x0a, 0x3e}};
static const GUID iid_icor_runtime_host =
    {0xcb2f6722, 0xab3a, 0x11d2, {0x9c, 0x40, 0x00, 0xc0, 0x4f, 0xa3, 0x0a, 0x3e}};
static const GUID clsid_clr_meta_host =
    {0x9280188d, 0x0e8e, 0x4867, {0xb3, 0x0c, 0x7f, 0xa8, 0x38, 0x84, 0xe8, 0xde}};
static const GUID iid_iclr_meta_host =
    {0xd332db9e, 0xb9b3, 0x4125, {0x82, 0x07, 0xa1, 0x48, 0x84, 0xf5, 0x32, 0x16}};
static const GUID iid_iclr_runtime_info =
    {0xbd39d1d2, 0xba2f, 0x486a, {0x89, 0xb0, 0xb4, 0xb0, 0xcb, 0x46, 0x68, 0x91}};
static const GUID clsid_clr_runtime_host =
    {0x90f1a06e, 0x7712, 0x4762, {0x86, 0xb5, 0x7a, 0x5e, 0xba, 0x6b, 0xdb, 0x02}};
static const GUID iid_iclr_runtime_host =
    {0x90f1a06c, 0x7712, 0x4762, {0x86, 0xb5, 0x7a, 0x5e, 0xba, 0x6b, 0xdb, 0x02}};

/* The runtime version both APIs ask for: .NET Framework 4, which Wine Mono
 * provides. */
static const WCHAR version[] = L"v4.0.30319";

typedef HRESULT (WINAPI *cor_bind_to_runtime_ex_fn)(const WCHAR *, const WCHAR *, DWORD, REFCLSID,
                                                     REFIID, void **);
typedef HRESULT (WINAPI *clr_create_instance_fn)(REFCLSID, REFIID, void **);

static int failed;

/* check <what> <hr>: print the result of a call, and remember a failure. */
static BOOL check(const char *what, HRESULT hr)
{
    printf(PREFIX "clr host: %s: 0x%08lx\n", what, (unsigned long)hr);
    if (hr == S_OK) return TRUE;
    failed = 1;
    return FALSE;
}

static void cor_runtime_host(HMODULE mscoree)
{
    cor_bind_to_runtime_ex_fn bind;
    ICorRuntimeHost *host;

    bind = (cor_bind_to_runtime_ex_fn)GetProcAddress(mscoree, "CorBindToRuntimeEx");
    if (!bind)
    {
        printf(PREFIX "clr host failed: mscoree.dll has no CorBindToRuntimeEx\n");
        failed = 1;
        return;
    }
    if (!check("CorBindToRuntimeEx", bind(version, NULL, 0, &clsid_cor_runtime_host,
                                          &iid_icor_runtime_host, (void **)&host)))
        return;
    check("ICorRuntimeHost::Start", ICorRuntimeHost_Start(host));
    ICorRuntimeHost_Release(host);
}

static void clr_runtime_host(HMODULE mscoree)
{
    clr_create_instance_fn create;
    ICLRMetaHost *meta;
    ICLRRuntimeInfo *info;
    ICLRRuntimeHost *host;

    create = (clr_create_instance_fn)GetProcAddress(mscoree, "CLRCreateInstance");
    if (!create)
    {
        printf(PREFIX "clr host failed: mscoree.dll has no CLRCreateInstance\n");
        failed = 1;
        return;
    }
    if (!check("CLRCreateInstance", create(&clsid_clr_meta_host, &iid_iclr_meta_host, (void **)&meta)))
        return;
    if (check("ICLRMetaHost::GetRuntime",
              meta->lpVtbl->GetRuntime(meta, version, &iid_iclr_runtime_info, (void **)&info)))
    {
        if (check("ICLRRuntimeInfo::GetInterface",
                  info->lpVtbl->GetInterface(info, &clsid_clr_runtime_host, &iid_iclr_runtime_host,
                                             (void **)&host)))
        {
            check("ICLRRuntimeHost::Start", ICLRRuntimeHost_Start(host));
            ICLRRuntimeHost_Release(host);
        }
        info->lpVtbl->Release(info);
    }
    meta->lpVtbl->Release(meta);
}

static void framework_release(void)
{
    DWORD release = 0, size = sizeof(release);
    LSTATUS status;

    status = RegGetValueA(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\NET Framework Setup\\NDP\\v4\\Full",
                          "Release", RRF_RT_REG_DWORD, NULL, &release, &size);
    printf(PREFIX "clr host: NDP v4 Full Release: status %ld, value 0x%lx\n", (long)status,
           (unsigned long)release);
    if (status != ERROR_SUCCESS || !release) failed = 1;
}

int main(void)
{
    HMODULE mscoree;

    setvbuf(stdout, NULL, _IONBF, 0);
    framework_release();
    if (!(mscoree = LoadLibraryA("mscoree.dll")))
    {
        printf(PREFIX "clr host failed: mscoree.dll does not load, error %lu\n", GetLastError());
        return 1;
    }
    cor_runtime_host(mscoree);
    clr_runtime_host(mscoree);
    if (failed)
    {
        printf(PREFIX "clr host failed\n");
        return 1;
    }
    printf(PREFIX "clr host ok\n");
    return 0;
}
