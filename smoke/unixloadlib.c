/* The unix library of smoke/unixload.c, whose header says what the two are
 * for. bundle-wine.sh builds it for the host beside the program, which loads
 * it by its path. Its constructor runs for a second, and dyld keeps the lock
 * every other dlopen() and dlclose() waits for until the constructor returns.
 * Its one call does nothing: Wine loads a library by name only when it has a
 * call table.
 */
#include <time.h>

typedef int NTSTATUS;
typedef NTSTATUS (*unixlib_entry_t)(void *args);

__attribute__((constructor)) static void hold_dlopen(void)
{
    struct timespec left = {1, 0};

    /* A signal, such as Wine's suspend signal, ends nanosleep() early */
    while (nanosleep(&left, &left))
        ;
}

static NTSTATUS nothing(void *args)
{
    return 0;
}

__attribute__((visibility("default"))) const unixlib_entry_t __wine_unix_call_funcs[] = {nothing};
__attribute__((visibility("default"))) const unixlib_entry_t __wine_unix_call_wow64_funcs[] = {nothing};
