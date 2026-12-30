/* Compile twice. The macOS sampler brackets each Windows request with
 * host timestamps. The same x64 process answers across system sleep. */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>

int main(void)
{
    LONG (WINAPI *query)(LARGE_INTEGER *, LARGE_INTEGER *) =
        (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryPerformanceCounter");
    LARGE_INTEGER nt, freq, win;
    LONGLONG previous = 0;
    unsigned int seq = 0, backwards = 0;

    if (!query) return 1;
    printf("ready %lu\n", GetCurrentProcessId());
    fflush(stdout);
    while (getchar() == '\n')
    {
        if (query(&nt, &freq) || !QueryPerformanceCounter(&win)) return 2;
        if (nt.QuadPart < previous || win.QuadPart < nt.QuadPart) ++backwards;
        previous = win.QuadPart;
        printf("%u %lld %lld %lld %u\n", ++seq, nt.QuadPart, win.QuadPart, freq.QuadPart, backwards);
        fflush(stdout);
    }
    return 0;
}
#else
#include <mach/mach_time.h>
#include <stdint.h>

static inline uint64_t counter(void)
{
    uint64_t value;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tisb" : "=r"(value) :: "memory");
    return value;
}

void snapshot(uint64_t *v)
{
    mach_timebase_info_data_t scale;
    mach_timebase_info(&scale);
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v[0]));
    v[1] = mach_absolute_time();
    v[2] = counter();
    v[3] = mach_continuous_time();
    v[4] = counter();
    v[5] = mach_absolute_time();
    for (int i = 1; i <= 5; i += 2)
        v[i] = (__uint128_t)v[i] * scale.numer / scale.denom;
}
#endif
