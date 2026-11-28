/* The program bundle-wine.sh builds for aarch64 and runs under the bundled
 * wine to check that a thread killed while it runs the code of a unix call
 * ends only when the call returns, without going back to the PE code that
 * made the call. The code of the call is host code, which may
 * hold locks of host libraries: a thread stopped in the Objective-C runtime's
 * method lookup holds the runtime's lock. ntdll ended such a thread with
 * pthread_exit() where it was stopped, AppKit's thread-local destructor took
 * the lock again, and libplatform killed the process (mach9 #234).
 *
 * The program loads the unix library smoke/unixhold.c from beside itself, by
 * its path, and a second thread calls the library's hold() as a unix call:
 * hold() holds a lock that the thread's destructor takes too. Once the
 * thread holds the lock, the case ends it:
 *
 *   exit                 NtTerminateProcess(NULL), the first step of
 *                        ExitProcess(), which ends every other thread; then
 *                        hold() may return, the destructor has to run, and
 *                        ExitProcess(42) ends the process
 *   suspended-exit       the same with the thread suspended first, as FEX
 *                        suspends every thread before an x86_64 process
 *                        ends
 *   exit-held            NtTerminateProcess(NULL) and ExitProcess(42) while
 *                        hold() keeps the lock; the call does not return
 *                        before the process ends, which has to end with 42
 *                        all the same
 *   terminate            TerminateThread(); then hold() may return and the
 *                        destructor has to run
 *   suspended-terminate  the same with the thread suspended first
 *
 * The suspended cases kill the thread in its suspend wait, the others with
 * the signal the wineserver sends a thread that runs. Before the fix every
 * case but exit-held killed the process in the destructor, and exit-held did
 * whenever that came before the end of the process.
 *
 * A thread whose end at the return is lost goes back into caller() and ends
 * at its next server call, which also runs the destructor; caller() sets
 * returned after the call, and a case fails when it is set once the
 * destructor ran. The terminate cases wait on the thread handle before they
 * let hold() return: the wineserver signals the thread at the kill, while
 * its unix call still runs, where Windows would signal it only once it has
 * left kernel mode.
 *
 * Each case is a process of its own, named on the command line, and prints
 * a line naming it once it passed. A destructor that does not run fails the
 * case after a second; a call that keeps the process shows as a run past
 * the caller's time limit.
 *
 * The program is native code: an x86 program has no unix call of its own.
 * The suspended cases take the path that FEX's suspend gives an x86_64
 * program's threads.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define PREFIX "wine-build smoke test: aarch64 "
#define MemoryWineLoadUnixLibByName 1002 /* Wine's include/winternl.h */

struct unicode_string
{
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
};

/* As in smoke/unixhold.c */
struct state
{
    int inside;
    int release;
    int left;
    int destroyed;
};

static struct state state;
static UINT64 unixlib[2]; /* the library's handle and its __wine_unix_call_funcs */
static LONG (WINAPI *dispatcher)(UINT64, unsigned int, void *);
static LONG (WINAPI *pNtTerminateProcess)(HANDLE, LONG);
static const char *name;

#define FAIL(...) do { \
        printf(PREFIX "%s failed, line %d: ", name, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
        fflush(stdout); \
        ExitProcess(1); \
    } while (0)

static void load(void)
{
    LONG (WINAPI *pNtQueryVirtualMemory)(HANDLE, const void *, int, void *, SIZE_T, SIZE_T *);
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    WCHAR path[MAX_PATH + 16] = L"\\??\\";
    struct unicode_string nt_name;
    void **ptr;
    WCHAR *p;
    LONG status;

    if (!GetModuleFileNameW(NULL, path + 4, MAX_PATH) || !(p = wcsrchr(path, '\\')))
        FAIL("GetModuleFileNameW failed, %lu", GetLastError());
    wcscpy(p + 1, L"unixhold.so");
    nt_name.Buffer = path;
    nt_name.Length = wcslen(path) * sizeof(WCHAR);
    nt_name.MaximumLength = nt_name.Length + sizeof(WCHAR);
    pNtQueryVirtualMemory = (void *)GetProcAddress(ntdll, "NtQueryVirtualMemory");
    pNtTerminateProcess = (void *)GetProcAddress(ntdll, "NtTerminateProcess");
    if (!(ptr = (void **)GetProcAddress(ntdll, "__wine_unix_call_dispatcher")))
        FAIL("ntdll has no __wine_unix_call_dispatcher");
    dispatcher = *ptr;
    status = pNtQueryVirtualMemory(GetCurrentProcess(), &nt_name, MemoryWineLoadUnixLibByName, unixlib,
                                   sizeof(unixlib), NULL);
    if (status) FAIL("loading %ls failed, %#lx", path, (unsigned long)status);
}

static int returned; /* the unix call returned into caller() */

static DWORD WINAPI caller(void *arg)
{
    LONG status = dispatcher(unixlib[1], 0, &state);

    __atomic_store_n(&returned, 1, __ATOMIC_SEQ_CST);
    return status;
}

/* wait up to a second for a field the library sets */
static void wait_for(int *field, const char *what)
{
    int i;

    for (i = 0; i < 1000 && !__atomic_load_n(field, __ATOMIC_SEQ_CST); i++) Sleep(1);
    if (!__atomic_load_n(field, __ATOMIC_SEQ_CST)) FAIL("%s", what);
}

/* GetThreadContext() returns once the thread is suspended */
static void suspend(HANDLE thread)
{
    CONTEXT context;

    if (SuspendThread(thread) == (DWORD)-1) FAIL("SuspendThread failed, %lu", GetLastError());
    context.ContextFlags = CONTEXT_CONTROL;
    if (!GetThreadContext(thread, &context)) FAIL("GetThreadContext failed, %lu", GetLastError());
}

static void release(void)
{
    __atomic_store_n(&state.release, 1, __ATOMIC_SEQ_CST);
    wait_for(&state.left, "the unix call did not return after the thread was killed");
    wait_for(&state.destroyed, "the thread's destructor did not run after its unix call returned");
    /* set before the destructor runs, if at all */
    if (__atomic_load_n(&returned, __ATOMIC_SEQ_CST)) FAIL("the killed thread returned from its unix call");
}

int main(int argc, char **argv)
{
    HANDLE thread;

    name = argc > 1 ? argv[1] : "";
    if (strcmp(name, "exit") && strcmp(name, "suspended-exit") && strcmp(name, "exit-held")
        && strcmp(name, "terminate") && strcmp(name, "suspended-terminate"))
    {
        printf(PREFIX "usage: unixcall.exe exit|suspended-exit|exit-held|terminate|suspended-terminate\n");
        return 4;
    }
    load();
    if (!(thread = CreateThread(NULL, 0, caller, NULL, 0, NULL))) FAIL("CreateThread failed, %lu", GetLastError());
    wait_for(&state.inside, "the thread did not enter the unix call");
    if (!strncmp(name, "suspended-", 10)) suspend(thread);

    if (strstr(name, "exit"))
    {
        pNtTerminateProcess(NULL, 42);
        if (strcmp(name, "exit-held")) release();
        printf(PREFIX "%s check ok\n", name);
        fflush(stdout);
        ExitProcess(42);
    }

    if (!TerminateThread(thread, 3)) FAIL("TerminateThread failed, %lu", GetLastError());
    if (WaitForSingleObject(thread, 1000)) FAIL("the terminated thread did not end");
    release();
    printf(PREFIX "%s check ok\n", name);
    return 0;
}
