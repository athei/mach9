/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that gdi32.dll exports
 * D3DKMTSetProcessSchedulingPriorityClass and that a call of it returns. Steam
 * calls it when it stops a game. Without the export, Wine binds a static
 * import to a stub that aborts the process with "unimplemented function"
 * (mach9 #344).
 *
 * The program gets the function with GetProcAddress(), calls it for its own
 * process with D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL, prints the status it
 * returns, then "d3dkmt priority ok", and exits with 0. Any status passes:
 * Wine's win32u answers STATUS_NOT_IMPLEMENTED. A missing export prints why
 * and exits with 1. The SDK headers have neither the function nor its enum,
 * so both are declared here as in Windows' d3dkmthk.h. */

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

#define D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL 2

typedef LONG (WINAPI *set_priority_class_fn)(HANDLE process, UINT priority);

int main(void)
{
    set_priority_class_fn set_priority_class;
    HMODULE gdi32;
    LONG status;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!(gdi32 = LoadLibraryA("gdi32.dll"))) {
        printf(PREFIX "d3dkmt priority failed: gdi32.dll does not load (error %lu)\n", GetLastError());
        return 1;
    }
    set_priority_class = (set_priority_class_fn)(void *)GetProcAddress(gdi32,
        "D3DKMTSetProcessSchedulingPriorityClass");
    if (!set_priority_class) {
        printf(PREFIX "d3dkmt priority failed: gdi32.dll does not export "
               "D3DKMTSetProcessSchedulingPriorityClass\n");
        return 1;
    }
    status = set_priority_class(GetCurrentProcess(), D3DKMT_SCHEDULINGPRIORITYCLASS_NORMAL);
    printf(PREFIX "d3dkmt priority: D3DKMTSetProcessSchedulingPriorityClass returned %#lx\n",
           (unsigned long)status);
    printf(PREFIX "d3dkmt priority ok\n");
    return 0;
}
