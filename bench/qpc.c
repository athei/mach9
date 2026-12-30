/* Build with llvm-mingw for x86_64 and aarch64. Run each executable
 * with and without MACH9_FAST_QPC=1 in separate Wine processes. */
#include <windows.h>
#include <stdio.h>

#define CALLS 1000000
#define THREADS 4

static LONG (WINAPI *query)(LARGE_INTEGER *, LARGE_INTEGER *);
static LONG64 last;

static DWORD WINAPI check_thread(void *arg)
{
    LARGE_INTEGER now;
    LONG64 before;
    unsigned int i;

    for (i = 0; i < CALLS / THREADS; ++i)
    {
        before = InterlockedCompareExchange64(&last, 0, 0);
        if (query(&now, NULL) || now.QuadPart < before) return 1;
        InterlockedCompareExchange64(&last, now.QuadPart, before);
    }
    return 0;
}

int main(void)
{
    LARGE_INTEGER start, end, now, freq;
    HANDLE threads[THREADS];
    DWORD code;
    unsigned int i;
    const LONG fault = (LONG)0xc0000005;
    void *unreadable = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);

    query = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryPerformanceCounter");
    if (!query || !unreadable) return 1;
    if (query(NULL, NULL) != fault || query(NULL, &freq) != fault ||
        query(unreadable, &freq) != fault || query(&now, unreadable) != fault) return 2;
    VirtualFree(unreadable, 0, MEM_RELEASE);
    if (query(&start, &freq) || freq.QuadPart != 10000000) return 3;
    Sleep(100);
    if (!QueryPerformanceCounter(&now) || query(&end, NULL) ||
        now.QuadPart - start.QuadPart < 900000 || end.QuadPart < now.QuadPart) return 4;

    for (i = 0; i < THREADS; ++i)
        if (!(threads[i] = CreateThread(NULL, 0, check_thread, NULL, 0, NULL))) return 5;
    if (WaitForMultipleObjects(THREADS, threads, TRUE, 30000) != WAIT_OBJECT_0) return 6;
    for (i = 0; i < THREADS; ++i)
    {
        if (!GetExitCodeThread(threads[i], &code) || code) return 7;
        CloseHandle(threads[i]);
    }

    if (!QueryPerformanceCounter(&start)) return 8;
    for (i = 0; i < CALLS; ++i)
        if (query(&now, NULL)) return 9;
    if (!QueryPerformanceCounter(&end) || end.QuadPart < now.QuadPart) return 10;
    printf("qpc: %.3f ns/call\n", (end.QuadPart - start.QuadPart) * 100.0 / CALLS);
    return 0;
}
