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
 *   terminate-held       TerminateThread() and ExitProcess(42) while hold()
 *                        keeps the lock; the process has to end with 42
 *   terminate-timeout    TerminateThread() while hold() keeps the lock past
 *                        the wineserver's limit for the end of such a thread
 *   terminate-exit       TerminateThread(); then hold() returns through
 *                        NtTerminateProcess(NULL), which ends the program's
 *                        other thread; runs in a child process
 *
 * The suspended cases kill the thread in its suspend wait, the others with
 * the signal the wineserver sends a thread that runs. Before the fix every
 * case but exit-held killed the process in the destructor, and exit-held did
 * whenever that came before the end of the process.
 *
 * A thread whose end at the return is lost goes back into caller() and ends
 * at its next server call, which also runs the destructor; caller() sets
 * returned after the call, and a case fails when it is set once the
 * destructor ran.
 *
 * As Windows signals a thread killed in kernel mode only once it has left
 * kernel mode, the wineserver signals a thread killed inside a unix call
 * only once the call has returned and the thread has ended: until then a
 * wait on the thread handle times out, GetExitCodeThread() returns
 * STILL_ACTIVE and ThreadIsTerminated returns 1. When the call does not
 * return within a second, the wineserver signals the thread all the same
 * (terminate-timeout), and the thread still ends when the call returns.
 *
 * Such a thread can still make requests from its call. In terminate-exit
 * its NtTerminateProcess(NULL) ends the last other thread, and the
 * wineserver must not end the calling thread inside that request: it
 * crashed on it. The case runs the program as a child, which ends with 3,
 * the exit code of the terminated thread, the last to end; the case checks
 * that and that the wineserver still answers.
 *
 * The process's main thread runs the Cocoa run loop as a system thread
 * without a TEB, which ntdll does not count among the threads that keep the
 * unix process and the wineserver cannot signal: at the end of the process
 * it finds its pipes closed at its next server request. It has to keep
 * running, as the main queue and the main run loop stay with it and other
 * threads wait for blocks they give it. Three cases run with watch()'s
 * timers on it and no held thread:
 *
 *   main-queue           NtTerminateProcess(NULL); then a request of the
 *                        main run loop that started after it returns with
 *                        an error, a block of the main queue runs on the
 *                        main thread, and both of wait_main()'s waits for
 *                        the main thread end in time; then ExitProcess(42)
 *   main-quit            NtTerminateProcess(NULL), then SIGQUIT to the
 *                        main thread, which may stop its run loop but must
 *                        neither end the unix process nor move the main
 *                        queue to another thread; then ExitProcess(42)
 *   linger               smoke/linger.c's parent, as the process
 *                        WINE_COMPATDB_APP_PID names: it starts
 *                        "unixcall.exe linger-child <parent>" and exits with
 *                        42, and its unix process stays until the child
 *                        exits
 *
 * One case checks the end of a process whose exit handlers are slow:
 *
 *   exit-slow            ExitProcess(42) with an exit handler of
 *                        smoke/unixhold.c that sleeps for 600 ms; the
 *                        process has to end with 42. The wineserver sent
 *                        SIGKILL 0.48 s after the process closed its socket,
 *                        while exit() ran its handlers (mach9 #306)
 *
 * A block of the main queue on another thread ends the process with 3. A
 * unix process that ends with 0 counted the end of the main thread as that
 * of a thread that kept it.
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
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define PREFIX "wine-build smoke test: aarch64 "
#define MemoryWineLoadUnixLibByName 1002 /* Wine's include/winternl.h */
#define ThreadIsTerminatedClass 20       /* ThreadIsTerminated */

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
    int exit;
    int on_main;
    int calls;
    int returns;
    int status;
    int queue_wait;
    int source_wait;
};

static struct state state;
static UINT64 unixlib[2]; /* the library's handle and its __wine_unix_call_funcs */
static LONG (WINAPI *dispatcher)(UINT64, unsigned int, void *);
static LONG (WINAPI *pNtTerminateProcess)(HANDLE, LONG);
static LONG (WINAPI *pNtQueryInformationThread)(HANDLE, int, void *, ULONG, ULONG *);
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
    pNtQueryInformationThread = (void *)GetProcAddress(ntdll, "NtQueryInformationThread");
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

/* the killed thread is still inside its unix call: not signaled, still
 * active, terminated */
static void check_inside(HANDLE thread, DWORD timeout)
{
    ULONG terminated = 0;
    DWORD ret, code;
    LONG status;

    if ((ret = WaitForSingleObject(thread, timeout)) != WAIT_TIMEOUT)
        FAIL("the thread was signaled inside its unix call, %#lx", ret);
    if (!GetExitCodeThread(thread, &code)) FAIL("GetExitCodeThread failed, %lu", GetLastError());
    if (code != STILL_ACTIVE) FAIL("the thread inside its unix call has the exit code %#lx", code);
    status = pNtQueryInformationThread(thread, ThreadIsTerminatedClass, &terminated, sizeof(terminated), NULL);
    if (status) FAIL("NtQueryInformationThread(ThreadIsTerminated) failed, %#lx", (unsigned long)status);
    if (terminated != 1) FAIL("ThreadIsTerminated gave %lu inside the unix call", terminated);
}

/* terminate-exit: run the case as a child, which the wineserver ends with the
 * terminated thread's exit code */
static int run_child(void)
{
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    char path[MAX_PATH], cmd[MAX_PATH + 32];
    DWORD ret, code;

    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileNameA failed, %lu", GetLastError());
    snprintf(cmd, sizeof(cmd), "\"%s\" %s-child", path, name);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcessA failed, %lu", GetLastError());
    if ((ret = WaitForSingleObject(pi.hProcess, 1500)) != WAIT_OBJECT_0) FAIL("the child did not end, %#lx", ret);
    /* a request of its own: the wineserver still answers */
    if (!GetExitCodeProcess(pi.hProcess, &code)) FAIL("GetExitCodeProcess failed, %lu", GetLastError());
    if (code != 3) FAIL("the child ended with %#lx, not 3", code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    printf(PREFIX "%s check ok\n", name);
    return 0;
}

/* the killed thread ended with code, within a second */
static void check_ended(HANDLE thread, DWORD want)
{
    DWORD ret, code;

    if ((ret = WaitForSingleObject(thread, 1000)) != WAIT_OBJECT_0) FAIL("the killed thread did not end, %#lx", ret);
    if (!GetExitCodeThread(thread, &code)) FAIL("GetExitCodeThread failed, %lu", GetLastError());
    if (code != want) FAIL("the killed thread has the exit code %#lx, not %#lx", code, want);
}

/* wait up to ms milliseconds for a counter the library raises to pass value */
static void wait_past(int *field, int value, DWORD ms, const char *what)
{
    DWORD start = GetTickCount();

    while (__atomic_load_n(field, __ATOMIC_SEQ_CST) <= value && GetTickCount() - start < ms) Sleep(1);
    if (__atomic_load_n(field, __ATOMIC_SEQ_CST) <= value) FAIL("%s", what);
}

/* watch() runs, and the main thread ran a block and made a request, each
 * awaited for up to ms milliseconds */
static void start_watch(DWORD ms)
{
    LONG status;

    if ((status = dispatcher(unixlib[1], 1, &state))) FAIL("watch() failed, %#lx", (unsigned long)status);
    wait_past(&state.on_main, 0, ms, "no block of the main queue ran on the main thread");
    wait_past(&state.returns, 0, ms, "no server request of the main run loop returned");
}

/* NtTerminateProcess(NULL), and a request of the main run loop that started
 * after it returned within ms milliseconds: the main thread found its pipes
 * closed */
static void end_main_thread(DWORD ms)
{
    int calls, status;

    pNtTerminateProcess(NULL, 42);
    calls = __atomic_load_n(&state.calls, __ATOMIC_SEQ_CST);
    wait_past(&state.returns, calls, ms, "no server request of the main run loop returned after the kill");
    if (!(status = __atomic_load_n(&state.status, __ATOMIC_SEQ_CST)))
        FAIL("a server request of the main thread succeeded after the kill");
}

static const char *wait_result(int result)
{
    switch (result)
    {
    case 1: return "ran on the main thread";
    case 2: return "ran on another thread";
    case 3: return "timed out after 1 s";
    default: return "no result";
    }
}

static void check_main_queue(void)
{
    int on_main;
    LONG status;

    start_watch(1000);
    end_main_thread(1000);
    on_main = __atomic_load_n(&state.on_main, __ATOMIC_SEQ_CST);
    wait_past(&state.on_main, on_main, 1000, "no block of the main queue ran on the main thread after the kill");
    if ((status = dispatcher(unixlib[1], 2, &state))) FAIL("wait_main() failed, %#lx", (unsigned long)status);
    if (state.queue_wait != 1 || state.source_wait != 1)
        FAIL("after the kill, a block on the main queue %s and a source of the main run loop %s",
             wait_result(state.queue_wait), wait_result(state.source_wait));
    printf(PREFIX "%s check ok\n", name);
    fflush(stdout);
    ExitProcess(42);
}

/* a block of the main queue that moved to another thread runs within 10 ms
 * and ends the process with 3; the waits are short enough that a failing
 * run prints its line within the time limit bundle-wine.sh sets */
static void check_main_quit(void)
{
    LONG status;

    start_watch(400);
    end_main_thread(400);
    if ((status = dispatcher(unixlib[1], 3, &state))) FAIL("pthread_kill() failed, %ld", status);
    Sleep(300);
    printf(PREFIX "%s check ok\n", name);
    fflush(stdout);
    ExitProcess(42);
}

static void check_slow_exit(void)
{
    LONG status;

    if ((status = dispatcher(unixlib[1], 4, &state))) FAIL("slow_exit() failed, %ld", status);
    printf(PREFIX "%s check ok\n", name);
    fflush(stdout);
    ExitProcess(42);
}

/* linger-child: as smoke/linger.c's child */
static int linger_child(HANDLE parent)
{
    DWORD start = GetTickCount(), code = 0;

    if (WaitForSingleObject(parent, 5000) != WAIT_OBJECT_0)
        FAIL("the parent did not end within 5000 ms");
    if (!GetExitCodeProcess(parent, &code) || code != 42) FAIL("the parent exited with %lu", code);
    printf(PREFIX "linger child: parent exited with %lu, waited %lu ms\n", code, GetTickCount() - start);
    fflush(stdout);
    Sleep(2000);
    printf(PREFIX "linger child exits\n");
    fflush(stdout);
    return 0;
}

/* linger: as smoke/linger.c's parent, with watch() running */
static int linger_parent(void)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 64];
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    HANDLE self, out;

    start_watch(1000);
    if (!GetModuleFileNameA(NULL, exe, sizeof(exe))
        || !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self,
                            SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)
        || !DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_OUTPUT_HANDLE), GetCurrentProcess(), &out, 0,
                            TRUE, DUPLICATE_SAME_ACCESS))
        FAIL("error %lu", GetLastError());
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = out;
    snprintf(cmd, sizeof(cmd), "\"%s\" linger-child 0x%llx", exe, (unsigned long long)(ULONG_PTR)self);
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcessA failed, %lu", GetLastError());
    printf(PREFIX "linger parent started the child\n");
    fflush(stdout);
    return 42;
}

int main(int argc, char **argv)
{
    DWORD start, elapsed;
    HANDLE thread;

    name = argc > 1 ? argv[1] : "";
    if (strcmp(name, "exit") && strcmp(name, "suspended-exit") && strcmp(name, "exit-held")
        && strcmp(name, "terminate") && strcmp(name, "suspended-terminate") && strcmp(name, "terminate-held")
        && strcmp(name, "terminate-timeout") && strcmp(name, "terminate-exit") && strcmp(name, "terminate-exit-child")
        && strcmp(name, "main-queue") && strcmp(name, "main-quit") && strcmp(name, "exit-slow")
        && strcmp(name, "linger") && !(argc == 3 && !strcmp(name, "linger-child")))
    {
        printf(PREFIX "usage: unixcall.exe exit|suspended-exit|exit-held|terminate|suspended-terminate"
               "|terminate-held|terminate-timeout|terminate-exit|main-queue|main-quit|exit-slow|linger\n");
        return 4;
    }
    if (!strcmp(name, "terminate-exit")) return run_child();
    if (!strcmp(name, "linger-child")) return linger_child((HANDLE)(ULONG_PTR)strtoull(argv[2], NULL, 0));
    load();
    if (!strcmp(name, "main-queue")) check_main_queue();
    if (!strcmp(name, "main-quit")) check_main_quit();
    if (!strcmp(name, "exit-slow")) check_slow_exit();
    if (!strcmp(name, "linger")) return linger_parent();
    if (!(thread = CreateThread(NULL, 0, caller, NULL, 0, NULL))) FAIL("CreateThread failed, %lu", GetLastError());
    wait_for(&state.inside, "the thread did not enter the unix call");
    if (!strncmp(name, "suspended-", 10)) suspend(thread);

    if (!strcmp(name, "exit") || !strcmp(name, "suspended-exit") || !strcmp(name, "exit-held"))
    {
        pNtTerminateProcess(NULL, 42);
        check_inside(thread, 0);
        if (strcmp(name, "exit-held"))
        {
            release();
            check_ended(thread, 42);
        }
        printf(PREFIX "%s check ok\n", name);
        fflush(stdout);
        ExitProcess(42);
    }

    start = GetTickCount();
    if (!TerminateThread(thread, 3)) FAIL("TerminateThread failed, %lu", GetLastError());
    if (!strcmp(name, "terminate-held"))
    {
        check_inside(thread, 0);
        printf(PREFIX "%s check ok\n", name);
        fflush(stdout);
        ExitProcess(42);
    }
    if (!strcmp(name, "terminate-exit-child"))
    {
        check_inside(thread, 0);
        __atomic_store_n(&state.exit, 1, __ATOMIC_SEQ_CST);
        __atomic_store_n(&state.release, 1, __ATOMIC_SEQ_CST);
        /* hold()'s NtTerminateProcess(NULL) ends this thread */
        Sleep(1000);
        FAIL("NtTerminateProcess(NULL) in the terminated thread's unix call did not end this thread");
    }
    if (!strcmp(name, "terminate-timeout"))
    {
        if (WaitForSingleObject(thread, 2000)) FAIL("the thread was not signaled past the wineserver's limit");
        elapsed = GetTickCount() - start;
        if (elapsed < 800) FAIL("the thread was signaled after %lu ms, inside its unix call", elapsed);
        check_ended(thread, 3);
        release();
        printf(PREFIX "%s check ok\n", name);
        return 0;
    }
    check_inside(thread, 200);
    release();
    check_ended(thread, 3);
    /* the end of the call, not the wineserver's limit, signaled the thread */
    if ((elapsed = GetTickCount() - start) >= 800) FAIL("the thread was signaled after %lu ms", elapsed);
    printf(PREFIX "%s check ok\n", name);
    return 0;
}
