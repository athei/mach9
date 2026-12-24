/* The program bundle-wine.sh builds for each PE architecture and leaves
 * waiting under the bundled wine, to check that the processes of a prefix end
 * when its wineserver is killed.
 *
 * Its threads wait for ever, each in one way: for an event, for either of two
 * events, alertably, in Sleep(), for an SRW lock and in a read of a pipe. The
 * main thread waits for its own process. With msync some of them sleep in
 * shared memory and without it in a read of a pipe from the wineserver, so
 * none of them notices by itself that the wineserver is gone. The program
 * prints its line once every thread is about to wait, and never exits. */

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

static HANDLE started, events[2], pipe_read, pipe_write;
static SRWLOCK lock = SRWLOCK_INIT;

static DWORD WINAPI wait_event(void *arg)
{
    ReleaseSemaphore(started, 1, NULL);
    return WaitForSingleObject(events[0], INFINITE);
}

static DWORD WINAPI wait_two(void *arg)
{
    ReleaseSemaphore(started, 1, NULL);
    return WaitForMultipleObjects(2, events, FALSE, INFINITE);
}

static DWORD WINAPI wait_alertable(void *arg)
{
    ReleaseSemaphore(started, 1, NULL);
    return WaitForSingleObjectEx(events[0], INFINITE, TRUE);
}

static DWORD WINAPI wait_sleep(void *arg)
{
    ReleaseSemaphore(started, 1, NULL);
    Sleep(INFINITE);
    return 0;
}

static DWORD WINAPI wait_lock(void *arg)
{
    ReleaseSemaphore(started, 1, NULL);
    AcquireSRWLockExclusive(&lock);
    return 0;
}

static DWORD WINAPI wait_pipe(void *arg)
{
    DWORD size;
    char c;

    ReleaseSemaphore(started, 1, NULL);
    return ReadFile(pipe_read, &c, 1, &size, NULL);
}

int main(void)
{
    static LPTHREAD_START_ROUTINE const waits[] =
        { wait_event, wait_two, wait_alertable, wait_sleep, wait_lock, wait_pipe };
    unsigned int i;

    started = CreateSemaphoreA(NULL, 0, ARRAYSIZE(waits), NULL);
    events[0] = CreateEventA(NULL, TRUE, FALSE, NULL);
    events[1] = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!started || !events[0] || !events[1] || !CreatePipe(&pipe_read, &pipe_write, NULL, 0))
    {
        printf("wine-build smoke test: %s waits failed: error %lu\n", ARCH, GetLastError());
        return 1;
    }
    AcquireSRWLockExclusive(&lock);
    for (i = 0; i < ARRAYSIZE(waits); i++)
    {
        if (CreateThread(NULL, 0, waits[i], NULL, 0, NULL)) continue;
        printf("wine-build smoke test: %s waits failed: thread error %lu\n", ARCH, GetLastError());
        return 1;
    }
    for (i = 0; i < ARRAYSIZE(waits); i++) WaitForSingleObject(started, INFINITE);
    Sleep(100);
    printf("wine-build smoke test: %s waits for ever\n", ARCH);
    fflush(stdout);
    WaitForSingleObject(GetCurrentProcess(), INFINITE);
    printf("wine-build smoke test: %s waits failed: a wait for the process ended\n", ARCH);
    return 1;
}
