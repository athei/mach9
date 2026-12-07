/* The program bundle-wine.sh builds for every arch of SMOKE_PE_ARCHS and runs
 * under the bundled wine to check that a thread suspended inside dlopen()
 * blocks no memory call of another thread, as Chromium's sampling profiler
 * suspends a thread and reads its stack with VirtualQuery() before it
 * resumes it.
 *
 * A thread loads the unix library smoke/unixloadlib.c from beside the
 * program by its path, whose constructor runs for a second while dyld holds
 * the lock every dlopen() and dlclose() waits for, and the program suspends
 * that thread inside the load. A second thread then makes ntdll call
 * dlopen() or dlclose() on the unix library of avicap32.dll, which the
 * program mapped without running its DllMain, in one of two cases named on
 * the command line:
 *
 *   load    the second thread has ntdll load the unix library, which is
 *           not loaded yet.
 *   unload  the program loads the unix library first, and the second thread
 *           unloads avicap32.dll, whose unmap closes the unix library.
 *
 * Then the program calls VirtualQuery() and resumes the first thread. Before
 * the fix in ntdll, the second thread called dlopen() or dlclose() while it
 * held virtual_mutex, which VirtualQuery() takes too, so the program never
 * got to resume the first thread.
 *
 * The program prints a line before each step and exits with 0 after its
 * "check ok" line. A failure prints a line saying what failed and exits with
 * 3; a hang is left for the caller's time limit.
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
#define MemoryWineLoadUnixLib 1000       /* Wine's include/winternl.h */
#define MemoryWineLoadUnixLibByName 1002

struct unicode_string
{
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
};

static LONG (WINAPI *pNtQueryVirtualMemory)(HANDLE, const void *, int, void *, SIZE_T, SIZE_T *);
static const char *name;
static struct unicode_string lib_name;
static HMODULE builtin;
static LONG by_name_state; /* 1 while the load by name runs, 2 after it */
static LONG by_name_status = -1, builtin_status = -1;

static DWORD WINAPI load_by_name(void *arg)
{
    UINT64 unixlib[2]; /* the library's handle and its call table */

    InterlockedExchange(&by_name_state, 1);
    by_name_status = pNtQueryVirtualMemory(GetCurrentProcess(), &lib_name, MemoryWineLoadUnixLibByName,
                                           unixlib, sizeof(unixlib), NULL);
    InterlockedExchange(&by_name_state, 2);
    return 0;
}

static LONG load_builtin_unixlib(void)
{
    UINT64 funcs;

    return pNtQueryVirtualMemory(GetCurrentProcess(), builtin, MemoryWineLoadUnixLib, &funcs, sizeof(funcs), NULL);
}

static DWORD WINAPI use_builtin(void *arg)
{
    if (!strcmp(name, "load"))
        builtin_status = load_builtin_unixlib();
    else
        builtin_status = FreeLibrary(builtin) ? 0 : GetLastError();
    return 0;
}

static int fail(const char *what)
{
    printf(PREFIX "unixload %s failed: %s, error %lu\n", name, what, GetLastError());
    return 3;
}

int main(int argc, char **argv)
{
    static WCHAR path[MAX_PATH + 16] = L"\\??\\";
    MEMORY_BASIC_INFORMATION info;
    HANDLE by_name, other;
    LONG status;
    WCHAR *p;

    setvbuf(stdout, NULL, _IONBF, 0);
    name = argc > 1 ? argv[1] : "";
    if (strcmp(name, "load") && strcmp(name, "unload"))
    {
        printf(PREFIX "usage: unixload.exe load|unload\n");
        return 4;
    }
    if (!GetModuleFileNameW(NULL, path + 4, MAX_PATH) || !(p = wcsrchr(path, '\\')))
        return fail("GetModuleFileNameW");
    wcscpy(p + 1, L"unixloadlib.so");
    lib_name.Buffer = path;
    lib_name.Length = wcslen(path) * sizeof(WCHAR);
    lib_name.MaximumLength = lib_name.Length + sizeof(WCHAR);
    pNtQueryVirtualMemory = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryVirtualMemory");
    if (!(builtin = LoadLibraryExA("avicap32.dll", NULL, DONT_RESOLVE_DLL_REFERENCES)))
        return fail("avicap32.dll did not load");
    if (!strcmp(name, "unload") && (status = load_builtin_unixlib()))
    {
        printf(PREFIX "unixload unload failed: loading avicap32's unix library returned %#lx\n",
               (unsigned long)status);
        return 3;
    }

    printf(PREFIX "unixload %s loading unixloadlib.so\n", name);
    if (!(by_name = CreateThread(NULL, 0, load_by_name, NULL, 0, NULL)))
        return fail("CreateThread");
    Sleep(300);
    if (SuspendThread(by_name) == (DWORD)-1)
        return fail("SuspendThread");
    if (InterlockedCompareExchange(&by_name_state, 0, 0) != 1)
    {
        printf(PREFIX "unixload %s failed: the load by name was not running when it was suspended (state %ld)\n",
               name, by_name_state);
        return 3;
    }
    printf(PREFIX "unixload %s suspended the load\n", name);
    if (!(other = CreateThread(NULL, 0, use_builtin, NULL, 0, NULL)))
        return fail("CreateThread");
    Sleep(300);
    printf(PREFIX "unixload %s calling VirtualQuery\n", name);
    if (!VirtualQuery(path, &info, sizeof(info)))
        return fail("VirtualQuery");
    printf(PREFIX "unixload %s resuming the load\n", name);
    if (ResumeThread(by_name) == (DWORD)-1)
        return fail("ResumeThread");
    if (WaitForSingleObject(by_name, 5000) || WaitForSingleObject(other, 5000))
        return fail("the threads did not end within 5 seconds");
    if (by_name_status || builtin_status)
    {
        printf(PREFIX "unixload %s failed: loading unixloadlib.so returned %#lx, the %s of avicap32 %#lx\n", name,
               (unsigned long)by_name_status, name, (unsigned long)builtin_status);
        return 3;
    }
    printf(PREFIX "unixload %s check ok\n", name);
    return 0;
}
