/* The program and the DLL bundle-wine.sh builds to check that Wine's
 * mscorwks.dll calls no function of Microsoft's mscoree.dll that passes the
 * call on to the runtime. That runtime can be mscorwks.dll itself, when .NET
 * Framework 4 is installed next to the support package of Wine Mono, and a
 * program for .NET Framework 2.0 then ran in circles until its stack was used
 * up.
 *
 * Built with NETSHIM_DLL it is the DLL, a stand-in for Microsoft's mscoree.dll.
 * It has the functions that mscorwks.dll shares with mscoree.dll, which only
 * note that they were called, and CLRCreateInstance with as much of
 * ICLRMetaHost and ICLRRuntimeInfo as mscorwks.dll needs to find the runtime
 * of .NET Framework 4, whose functions of the same names return
 * RUNTIME4_RESULT here.
 *
 * The program calls the functions of the package's v2.0.50727\mscorwks.dll.
 * Its argument is the case:
 * - four: with the DLL. Each function calls that of .NET Framework 4.
 * - none: the same, but .NET Framework 4 is missing, so they return a failure.
 * - wine: without the DLL, the calls get to Wine's mscoree.dll.
 *
 * It prints "net shim <case> ok" and exits with 0, or prints what is wrong
 * and exits with 1. */

#include <stdio.h>
#include <string.h>
#include <windows.h>

#ifndef __i386__
#error "the support package of Wine Mono has a 32-bit mscorwks.dll only"
#endif

#define PREFIX "wine-build smoke test: i686 net shim "
#define RUNTIME4_RESULT 42

#ifdef NETSHIM_DLL

#define EXPORT __declspec(dllexport)

/* What the program reads and sets. */
EXPORT const char *netshim_called;
EXPORT BOOL netshim_has_runtime4;
/* Set by the functions of .NET Framework 4 that return nothing. */
EXPORT const char *netshim_runtime4_called;
EXPORT void *netshim_freed;

/* RUNTIME4 is the function of .NET Framework 4, SHARED also the one of the
 * same name in mscoree.dll. */
#define RUNTIME4(type, name, args) static type WINAPI runtime4_##name args { return (type)RUNTIME4_RESULT; }
#define SHARED(type, name, args) \
    EXPORT type WINAPI name args { netshim_called = #name; return (type)0; } \
    RUNTIME4(type, name, args)

SHARED(HRESULT, LoadStringRC, (UINT id, WCHAR *buffer, int size, int quiet))
SHARED(HRESULT, LoadStringRCEx, (LCID locale, UINT id, WCHAR *buffer, int size, int quiet, int *len))
SHARED(HRESULT, ClrCreateManagedInstance, (const WCHAR *type, const GUID *iid, void **object))
SHARED(HRESULT, CoInitializeCor, (DWORD flags))
SHARED(HRESULT, GetAssemblyMDImport, (const WCHAR *file, const GUID *iid, void **object))
SHARED(BOOLEAN, StrongNameSignatureVerification, (const WCHAR *file, DWORD flags, DWORD *out))
SHARED(BOOLEAN, StrongNameSignatureVerificationEx, (const WCHAR *file, BOOLEAN force, BOOLEAN *verified))
SHARED(BOOLEAN, StrongNameTokenFromAssembly, (const WCHAR *file, BYTE **token, ULONG *size))
SHARED(BOOL, _CorDllMain, (HINSTANCE instance, DWORD reason, void *reserved))
SHARED(LONG, _CorExeMain, (void))
SHARED(LONG, _CorExeMain2, (BYTE *memory, DWORD size, WCHAR *image, WCHAR *loader, WCHAR *cmdline))
RUNTIME4(HRESULT, DllGetClassObjectInternal, (const GUID *clsid, const GUID *iid, void **object))
RUNTIME4(HRESULT, DllCanUnloadNowInternal, (void))
RUNTIME4(DWORD, StrongNameErrorInfo, (void))

static void WINAPI runtime4_CoEEShutDownCOM(void)
{
    netshim_runtime4_called = "CoEEShutDownCOM";
}

static void WINAPI runtime4_StrongNameFreeBuffer(BYTE *buffer)
{
    netshim_runtime4_called = "StrongNameFreeBuffer";
    netshim_freed = buffer;
}

#define ENTRY(name) {#name, (void *)runtime4_##name}
static const struct { const char *name; void *proc; } runtime4_functions[] = {
    ENTRY(LoadStringRC), ENTRY(LoadStringRCEx), ENTRY(ClrCreateManagedInstance), ENTRY(CoInitializeCor),
    ENTRY(GetAssemblyMDImport), ENTRY(StrongNameSignatureVerification), ENTRY(StrongNameSignatureVerificationEx),
    ENTRY(StrongNameTokenFromAssembly), ENTRY(_CorDllMain), ENTRY(_CorExeMain), ENTRY(_CorExeMain2),
    ENTRY(DllGetClassObjectInternal), ENTRY(DllCanUnloadNowInternal), ENTRY(StrongNameErrorInfo),
    ENTRY(CoEEShutDownCOM), ENTRY(StrongNameFreeBuffer),
};

EXPORT void WINAPI CoEEShutDownCOM(void)
{
    netshim_called = "CoEEShutDownCOM";
}

EXPORT void WINAPI StrongNameFreeBuffer(BYTE *buffer)
{
    netshim_called = "StrongNameFreeBuffer";
}

/* The C runtime calls this at the end of the process. */
EXPORT void WINAPI CorExitProcess(int code)
{
}

/* One object is both interfaces. Their functions get_runtime and get_proc
 * have different places in the table. */
static HRESULT WINAPI query_interface(void *object, const GUID *iid, void **out)
{
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI add_ref(void *object)
{
    return 2;
}

static ULONG WINAPI release(void *object)
{
    return 1;
}

static HRESULT WINAPI get_proc(void *object, const char *name, void **proc)
{
    unsigned int i;

    *proc = NULL;
    for (i = 0; i < sizeof(runtime4_functions) / sizeof(runtime4_functions[0]); i++)
        if (!strcmp(name, runtime4_functions[i].name)) *proc = runtime4_functions[i].proc;
    return *proc ? S_OK : E_FAIL;
}

static const void *const runtime_info_functions[] = {
    query_interface, add_ref, release,
    NULL, /* GetVersionString */
    NULL, /* GetRuntimeDirectory */
    NULL, /* IsLoaded */
    NULL, /* LoadErrorString */
    NULL, /* LoadLibrary */
    get_proc,
};
static const void *const *runtime_info = runtime_info_functions;

static HRESULT WINAPI get_runtime(void *object, const WCHAR *version, const GUID *iid, void **out)
{
    *out = NULL;
    if (!netshim_has_runtime4 || wcscmp(version, L"v4.0.30319")) return E_FAIL;
    *out = &runtime_info;
    return S_OK;
}

static const void *const meta_host_functions[] = {query_interface, add_ref, release, get_runtime};
static const void *const *meta_host = meta_host_functions;

EXPORT HRESULT WINAPI CLRCreateInstance(const GUID *clsid, const GUID *iid, void **out)
{
    *out = &meta_host;
    return S_OK;
}

#else

static HMODULE mscorwks;
static const char **called;
static int failed;

static void *function(const char *name)
{
    void *proc = (void *)GetProcAddress(mscorwks, name);

    if (!proc)
    {
        printf(PREFIX "failed: mscorwks.dll has no %s\n", name);
        ExitProcess(1);
    }
    if (called) *called = NULL;
    return proc;
}

/* check <function> <result> <whether that is right>, after a call with the DLL. */
static void check(const char *name, LONG result, BOOL right)
{
    printf(PREFIX "%s: %#lx\n", name, result);
    if (*called) printf(PREFIX "failed: %s called %s in mscoree.dll\n", name, *called);
    else if (!right) printf(PREFIX "failed: %s returned the wrong value\n", name);
    if (*called || !right) failed = 1;
}

static const char **runtime4_called;

/* check_void <function> <whether .NET Framework 4 is there>: check for a
 * function that returns nothing that it called the one there, or none. */
static void check_void(const char *name, BOOL runtime4)
{
    const char *got = *runtime4_called;

    check(name, 0, runtime4 ? got && !strcmp(got, name) : !got);
    *runtime4_called = NULL;
}

/* CALL <type> <function> <parameters> <arguments> <what is right without
 * .NET Framework 4>, inside with_shim. */
#define CALL(type, name, types, args, failure)                              \
    do {                                                                    \
        type (WINAPI *func) types = (type (WINAPI *) types)function(#name); \
        LONG result = func args;                                            \
        check(#name, result, runtime4 ? result == RUNTIME4_RESULT : (failure)); \
    } while (0)

static void with_shim(BOOL runtime4)
{
    char path[MAX_PATH], *name;
    HMODULE mscoree;
    WCHAR buffer[10];
    BOOLEAN verified;
    BYTE *token;
    DWORD flags;
    void *object, **freed;
    ULONG size;
    GUID iid = {0};
    int len;

    GetModuleFileNameA(NULL, path, sizeof(path));
    name = strrchr(path, '\\') + 1;
    strcpy(name, "mscoree.dll");
    mscoree = LoadLibraryA(path);
    if (!mscoree || !(called = (const char **)GetProcAddress(mscoree, "netshim_called")))
    {
        printf(PREFIX "failed: %s does not load, error %lu\n", path, GetLastError());
        ExitProcess(1);
    }
    *(BOOL *)GetProcAddress(mscoree, "netshim_has_runtime4") = runtime4;

    CALL(HRESULT, LoadStringRC, (UINT, WCHAR *, int, int), (1, buffer, 10, 1), FAILED(result));
    CALL(HRESULT, LoadStringRCEx, (LCID, UINT, WCHAR *, int, int, int *), (0, 1, buffer, 10, 1, &len), FAILED(result));
    CALL(HRESULT, ClrCreateManagedInstance, (const WCHAR *, const GUID *, void **), (L"type", &iid, &object), FAILED(result));
    CALL(HRESULT, CoInitializeCor, (DWORD), (0), FAILED(result));
    CALL(HRESULT, GetAssemblyMDImport, (const WCHAR *, const GUID *, void **), (L"file", &iid, &object), FAILED(result));
    CALL(HRESULT, DllGetClassObjectInternal, (const GUID *, const GUID *, void **), (&iid, &iid, &object), FAILED(result));
    CALL(HRESULT, DllCanUnloadNowInternal, (void), (), result == S_FALSE);
    CALL(BOOLEAN, StrongNameSignatureVerification, (const WCHAR *, DWORD, DWORD *), (L"file", 0, &flags), !result);
    CALL(BOOLEAN, StrongNameSignatureVerificationEx, (const WCHAR *, BOOLEAN, BOOLEAN *), (L"file", TRUE, &verified), !result);
    CALL(BOOLEAN, StrongNameTokenFromAssembly, (const WCHAR *, BYTE **, ULONG *), (L"file", &token, &size), !result);
    CALL(DWORD, StrongNameErrorInfo, (void), (), FAILED(result));
    CALL(BOOL, _CorDllMain, (HINSTANCE, DWORD, void *), (GetModuleHandleA(NULL), DLL_PROCESS_ATTACH, NULL), !result);
    CALL(LONG, _CorExeMain2, (BYTE *, DWORD, WCHAR *, WCHAR *, WCHAR *), (NULL, 0, NULL, NULL, NULL), result == -1);
    CALL(LONG, _CorExeMain, (void), (), result == -1);

    runtime4_called = (const char **)GetProcAddress(mscoree, "netshim_runtime4_called");
    freed = (void **)GetProcAddress(mscoree, "netshim_freed");
    ((void (WINAPI *)(void))function("CoEEShutDownCOM"))();
    check_void("CoEEShutDownCOM", runtime4);
    ((void (WINAPI *)(BYTE *))function("StrongNameFreeBuffer"))((BYTE *)&size);
    check_void("StrongNameFreeBuffer", runtime4);
    if (*freed != (runtime4 ? &size : NULL))
    {
        printf(PREFIX "failed: StrongNameFreeBuffer passed on %p for %p\n", *freed, (void *)&size);
        failed = 1;
    }
}

/* Wine's mscoree.dll says that every assembly is verified. */
static void with_wine(void)
{
    BOOLEAN (WINAPI *verify)(const WCHAR *, BOOLEAN, BOOLEAN *) =
        (BOOLEAN (WINAPI *)(const WCHAR *, BOOLEAN, BOOLEAN *))function("StrongNameSignatureVerificationEx");
    BOOLEAN verified = FALSE, result = verify(L"file", TRUE, &verified);

    printf(PREFIX "StrongNameSignatureVerificationEx: %d, verified %d\n", result, verified);
    if (!result || !verified)
    {
        printf(PREFIX "failed: the call did not get to Wine's mscoree.dll\n");
        failed = 1;
    }
}

int main(int argc, char **argv)
{
    static const char runtime[] = "\\Microsoft.NET\\Framework\\v2.0.50727\\mscorwks.dll";
    char path[MAX_PATH + sizeof(runtime)];

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) return 1;
    GetWindowsDirectoryA(path, MAX_PATH);
    strcat(path, runtime);
    if (!(mscorwks = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)))
    {
        printf(PREFIX "failed: %s does not load, error %lu\n", path, GetLastError());
        return 1;
    }
    if (!strcmp(argv[1], "wine")) with_wine();
    else with_shim(!strcmp(argv[1], "four"));
    if (!failed) printf(PREFIX "%s ok\n", argv[1]);
    return failed;
}

#endif
