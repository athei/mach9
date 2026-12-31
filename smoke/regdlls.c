/* The DLLs bundle-wine.sh builds and has setupapi register from an INF file,
 * as wineboot registers those of wine.inf when it creates or updates a
 * prefix. rundll32.exe calls DllRegisterServer of each in the order of the
 * file:
 *
 * - REGDLLS_SHIM stands in for Microsoft's mscoree.dll. Its DllRegisterServer
 *   picks a runtime, calls DllRegisterServerInternal(module, directory) in
 *   the runtime's mscorwks.dll and returns the result. In a prefix that has
 *   the support package of Wine Mono, that mscorwks.dll can be Wine's. The
 *   DLL calls the one of each runtime the package has. It is built as
 *   mscoree.dll, so rundll32.exe also calls its CorExitProcess when it ends.
 *   Like Microsoft's, that passes the call on to the runtime, and it prints
 *   when the runtime calls it again instead of ending the process.
 * - REGDLLS_CRASH writes to address 0.
 * - REGDLLS_LAST only prints that it was called: a DLL that crashes must not
 *   keep those after it from being registered.
 *
 * Each prints a line that ends in "ok" when its part works. */

#include <stdio.h>
#include <windows.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " registration: "

static void print(const char *text)
{
    DWORD written;

    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, strlen(text), &written, NULL);
}

#ifdef REGDLLS_SHIM

typedef HRESULT (WINAPI *register_internal_fn)(HINSTANCE, const WCHAR *);

static HINSTANCE self;
static HMODULE runtime;

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    self = instance;
    return TRUE;
}

static HRESULT register_runtime(const WCHAR *version)
{
    WCHAR directory[MAX_PATH], path[MAX_PATH];
    register_internal_fn func;
    char text[200];
    HMODULE module;
    HRESULT hr;

    GetWindowsDirectoryW(path, MAX_PATH);
    swprintf(directory, MAX_PATH, L"%ls\\Microsoft.NET\\Framework\\%ls\\", path, version);
    swprintf(path, MAX_PATH, L"%lsmscorwks.dll", directory);
    if (!(module = LoadLibraryExW(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH)))
    {
        sprintf(text, PREFIX "%ls does not load, error %lu\n", path, GetLastError());
        print(text);
        return E_FAIL;
    }
    if (!(func = (register_internal_fn)GetProcAddress(module, "DllRegisterServerInternal")))
    {
        print(PREFIX "mscorwks.dll has no DllRegisterServerInternal\n");
        return E_FAIL;
    }
    runtime = module;
    hr = func(self, directory);
    sprintf(text, PREFIX "DllRegisterServerInternal of %ls: 0x%08lx\n", version, (unsigned long)hr);
    print(text);
    return hr;
}

__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void)
{
    HMODULE pinned;

    /* setupapi unloads the DLLs before rundll32.exe ends. Microsoft's stays. */
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                       (const WCHAR *)self, &pinned);
    if (register_runtime(L"v1.1.4322") != S_OK || register_runtime(L"v2.0.50727") != S_OK) return E_FAIL;
    print(PREFIX "runtimes ok\n");
    return S_OK;
}

__declspec(dllexport) void WINAPI CorExitProcess(int code)
{
    static int calls;
    void (WINAPI *func)(int) = NULL;

    if (runtime) func = (void (WINAPI *)(int))GetProcAddress(runtime, "CorExitProcess");
    if (!func) return;
    if (++calls > 2)
    {
        print(PREFIX "mscorwks.dll and mscoree.dll pass CorExitProcess to each other\n");
        TerminateProcess(GetCurrentProcess(), 1);
    }
    print(PREFIX "CorExitProcess\n");
    func(code);
}

#elif defined(REGDLLS_CRASH)

__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void)
{
    print(PREFIX "crashing\n");
    *(volatile int *)0 = 0;
    print(PREFIX "a write to address 0 did not crash\n");
    ExitProcess(1);
}

#elif defined(REGDLLS_LAST)

__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void)
{
    print(PREFIX "after a crash ok\n");
    return S_OK;
}

#else
#error "no DLL chosen"
#endif
