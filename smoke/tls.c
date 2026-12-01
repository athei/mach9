/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that a thread it starts with CreateThread() gets
 * what the loader sets up for each thread after the first:
 *
 *   - its own copy of the program's thread-local variable, with the
 *     variable's initial value, which it reads, writes and reads again, while
 *     the main thread's copy keeps the value the main thread wrote before;
 *   - one DLL_THREAD_ATTACH and one DLL_THREAD_DETACH in
 *     tlscount-<arch>.dll (smoke/tlscount.c), which the program loads
 *     before it starts the thread;
 *   - at its exit, one call of the callback of an FLS index, with the value
 *     the thread set.
 *
 * The 32-bit ntdll of a wow64 process took every thread after the first for
 * one with a 64-bit entry point and skipped all of this, so the i686 program
 * crashed at the thread's first read of the variable.
 *
 * The thread runs no C runtime code. The program waits WAIT_MS for it,
 * prints what it found in one line, then "tls check ok", and exits with 0. A
 * failed check prints why and exits with 1. */

#include <stdio.h>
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
#define WAIT_MS 5000
#define TLS_INITIAL 0x1234
#define TLS_THREAD 0x5678
#define TLS_MAIN 0x7

/* llvm-mingw puts it in the image's TLS section, as MSVC does a
 * __declspec(thread) one, which clang takes only with -fms-extensions */
static _Thread_local volatile int tls_value = TLS_INITIAL;
static int thread_read, thread_reread;
static BOOL fls_set;
static DWORD fls_index;
static int fls_marker;
static volatile LONG fls_calls;
static volatile DWORD fls_tid;

static void fail(const char *what)
{
    printf(PREFIX "tls failed: %s\n", what);
    ExitProcess(1);
}

static void WINAPI fls_callback(void *data)
{
    if (data != &fls_marker) return;
    fls_tid = GetCurrentThreadId();
    InterlockedIncrement(&fls_calls);
}

static DWORD WINAPI thread_proc(void *arg)
{
    thread_read = tls_value;
    tls_value = TLS_THREAD;
    thread_reread = tls_value;
    fls_set = FlsSetValue(fls_index, &fls_marker);
    return 0;
}

int main(void)
{
    void (*watch)(DWORD);
    void (*counts)(LONG *, LONG *);
    LONG attaches, detaches;
    DWORD tid, code = ~0u;
    HMODULE dll;
    HANDLE thread;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!(dll = LoadLibraryA("tlscount-" ARCH ".dll"))) fail("tlscount-" ARCH ".dll did not load");
    watch = (void *)GetProcAddress(dll, "watch");
    counts = (void *)GetProcAddress(dll, "counts");
    if (!watch || !counts) fail("tlscount-" ARCH ".dll has no watch or counts");
    if ((fls_index = FlsAlloc(fls_callback)) == FLS_OUT_OF_INDEXES) fail("FlsAlloc failed");

    tls_value = TLS_MAIN;
    if (!(thread = CreateThread(NULL, 0, thread_proc, NULL, CREATE_SUSPENDED, &tid)))
        fail("CreateThread failed");
    watch(tid);
    ResumeThread(thread);
    if (WaitForSingleObject(thread, WAIT_MS)) fail("the thread did not end within 5 seconds");
    GetExitCodeThread(thread, &code);
    counts(&attaches, &detaches);

    printf(PREFIX "tls: the thread's thread-local read %#x, it wrote %#x and read %#x, the main thread kept %#x; "
           "%ld DLL_THREAD_ATTACH, %ld DLL_THREAD_DETACH; FLS callback called %ld times%s; exit code %lu\n",
           thread_read, TLS_THREAD, thread_reread, tls_value, attaches, detaches, fls_calls,
           fls_calls && fls_tid != tid ? " on another thread" : "", code);
    if (code) fail("the thread did not exit with 0");
    if (thread_read != TLS_INITIAL) fail("the thread's copy of the variable did not start at its initial value");
    if (thread_reread != TLS_THREAD) fail("the thread did not read back what it wrote");
    if (tls_value != TLS_MAIN) fail("the thread's write changed the main thread's copy");
    if (attaches != 1 || detaches != 1) fail("the DLL did not get one attach and one detach for the thread");
    if (!fls_set) fail("FlsSetValue failed on the thread");
    if (fls_calls != 1 || fls_tid != tid) fail("the FLS callback did not run once on the thread");
    printf(PREFIX "tls check ok\n");
    return 0;
}
