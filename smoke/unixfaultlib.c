/* The unix library of smoke/unixfault.c, whose header says what the two are
 * for. bundle-wine.sh builds it for the host beside the program, which loads
 * it by its path. Call 0 calls abort(), call 1 reads the address it is given,
 * which the program makes 0. The table for WoW64 callers is the same.
 */
#include <stdlib.h>

typedef int NTSTATUS;
typedef NTSTATUS (*unixlib_entry_t)(void *args);

static NTSTATUS call_abort(void *args)
{
    abort();
}

static NTSTATUS read_address(void *args)
{
    return *(volatile int *)args;
}

__attribute__((visibility("default"))) const unixlib_entry_t __wine_unix_call_funcs[] = {call_abort, read_address};
__attribute__((visibility("default"))) const unixlib_entry_t __wine_unix_call_wow64_funcs[] = {call_abort, read_address};
