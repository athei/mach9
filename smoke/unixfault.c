/* The program bundle-wine.sh builds for every arch of SMOKE_PE_ARCHS and runs
 * under the bundled wine to check how a fault inside the code of a unix
 * call ends. The program loads the unix library smoke/unixfaultlib.c from
 * beside itself, by its path, and makes one of its calls, named on the
 * command line:
 *
 *   abort  the library calls abort(). Wine raises the SIGABRT as
 *          EXCEPTION_WINE_ASSERTION, which no handler of the program can
 *          continue, and the process ends with that code, whose low 8 bits
 *          are 1. Before the fix in ntdll, the exception was dispatched
 *          without the custom x18 ABI on macOS, the dispatcher faulted on
 *          its TEB, and the unix call returned STATUS_ACCESS_VIOLATION
 *          into the library's caller, which went on with the state the
 *          library left half done: Mesa then held a lock forever.
 *   null   the library reads address 0. ntdll takes a page fault inside a
 *          unix call for a failure of the call, which returns
 *          STATUS_ACCESS_VIOLATION; the program prints a line naming the
 *          case and exits with 0 when it does.
 *
 * Each case prints a line before the call. A failure prints a line saying
 * what failed and exits with 3, never with the abort case's 1. An x86
 * program has no unix call of its own, so the x86_64 program loads
 * unixfaultec.dll, this source built as an ARM64EC DLL with -DUNIXFAULT_DLL,
 * from beside itself and calls its run(); an i686 program makes the call
 * through WoW64, which uses the library's WoW64 table.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#if defined(__arm64ec__) || defined(__x86_64__)
#define PREFIX "wine-build smoke test: x86_64 "
#elif defined(__aarch64__)
#define PREFIX "wine-build smoke test: aarch64 "
#else
#define PREFIX "wine-build smoke test: i686 "
#endif
#define MemoryWineLoadUnixLibByName 1002 /* Wine's include/winternl.h */

struct unicode_string
{
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
};

#if !defined(__x86_64__) || defined(__arm64ec__)
#ifdef UNIXFAULT_DLL
__declspec(dllexport) int run(const char *name)
#else
static int run(const char *name)
#endif
{
    LONG (WINAPI *pNtQueryVirtualMemory)(HANDLE, const void *, int, void *, SIZE_T, SIZE_T *);
    LONG (WINAPI *dispatcher)(UINT64, unsigned int, void *);
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    WCHAR path[MAX_PATH + 16] = L"\\??\\";
    struct unicode_string nt_name;
    UINT64 unixlib[2]; /* the library's handle and its call table */
    unsigned int code = strcmp(name, "abort") ? 1 : 0;
    void **ptr;
    WCHAR *p;
    LONG status;

    if (!GetModuleFileNameW(NULL, path + 4, MAX_PATH) || !(p = wcsrchr(path, '\\')))
    {
        printf(PREFIX "%s failed: GetModuleFileNameW failed, %lu\n", name, GetLastError());
        return 3;
    }
    wcscpy(p + 1, L"unixfaultlib.so");
    nt_name.Buffer = path;
    nt_name.Length = wcslen(path) * sizeof(WCHAR);
    nt_name.MaximumLength = nt_name.Length + sizeof(WCHAR);
    pNtQueryVirtualMemory = (void *)GetProcAddress(ntdll, "NtQueryVirtualMemory");
    if (!(ptr = (void **)GetProcAddress(ntdll, "__wine_unix_call_dispatcher")))
    {
        printf(PREFIX "%s failed: ntdll has no __wine_unix_call_dispatcher\n", name);
        return 3;
    }
    dispatcher = *ptr;
    if ((status = pNtQueryVirtualMemory(GetCurrentProcess(), &nt_name, MemoryWineLoadUnixLibByName, unixlib,
                                        sizeof(unixlib), NULL)))
    {
        printf(PREFIX "%s failed: loading %ls failed, %#lx\n", name, path, (unsigned long)status);
        return 3;
    }
    printf(PREFIX "%s calling\n", name);
    fflush(stdout);
    status = dispatcher(unixlib[1], code, NULL);
    if (code == 1 && status == (LONG)0xc0000005)
    {
        printf(PREFIX "%s check ok\n", name);
        return 0;
    }
    printf(PREFIX "%s failed: the unix call returned %#lx\n", name, (unsigned long)status);
    return 3;
}
#endif

#ifndef UNIXFAULT_DLL
int main(int argc, char **argv)
{
    const char *name = argc > 1 ? argv[1] : "";

    setvbuf(stdout, NULL, _IONBF, 0);
    if (strcmp(name, "abort") && strcmp(name, "null"))
    {
        printf(PREFIX "usage: unixfault.exe abort|null\n");
        return 4;
    }
#if !defined(__x86_64__) || defined(__arm64ec__)
    return run(name);
#else
    {
        HMODULE dll = LoadLibraryA("unixfaultec.dll");
        int (*pRun)(const char *) = dll ? (void *)GetProcAddress(dll, "run") : NULL;

        if (!pRun)
        {
            printf(PREFIX "%s failed: unixfaultec.dll or its run() did not load, error %lu\n",
                   name, GetLastError());
            return 3;
        }
        return pRun(name);
    }
#endif
}
#endif
