/* The DLL smoke/tls.c loads, which bundle-wine.sh builds beside tls.exe for
 * each of its architectures as tlscount-<arch>.dll. watch() names the thread
 * whose DLL_THREAD_ATTACH and DLL_THREAD_DETACH the DLL counts, and counts()
 * returns both counts. tls.exe names a thread it created suspended, so that
 * the attach comes after watch(). */

#include <windows.h>

static volatile DWORD watched;
static volatile LONG attaches, detaches;

__declspec(dllexport) void watch(DWORD tid)
{
    watched = tid;
}

__declspec(dllexport) void counts(LONG *attach, LONG *detach)
{
    *attach = attaches;
    *detach = detaches;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (!watched || GetCurrentThreadId() != watched) return TRUE;
    if (reason == DLL_THREAD_ATTACH) InterlockedIncrement(&attaches);
    else if (reason == DLL_THREAD_DETACH) InterlockedIncrement(&detaches);
    return TRUE;
}
