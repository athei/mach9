/* The unix library of smoke/unixcall.c, whose header says what the two are
 * for. bundle-wine.sh builds it for the host beside the program, which loads
 * it by its path and calls hold() as a unix call.
 *
 * hold() takes an os_unfair_lock, the kind of lock the Objective-C runtime
 * holds in its method lookup, and gives the thread a thread-local value whose
 * destructor takes the lock too, as AppKit's thread data destructor sends a
 * message. It keeps the lock until the program sets release, or for 30
 * seconds. A thread that pthread_exit() ends while it holds the lock runs
 * the destructor, which then locks a lock the thread holds itself, and
 * libplatform kills the process. When the program set exit too, hold() then
 * calls ntdll's NtTerminateProcess(NULL), as host code that makes Wine calls
 * does.
 *
 * The fields of struct state are those of the program's; each is written by
 * one side and read by the other.
 */
#include <dlfcn.h>
#include <os/lock.h>
#include <pthread.h>
#include <unistd.h>

struct state
{
    int inside;    /* hold() holds the lock */
    int release;   /* set by the program: hold() gives the lock back */
    int left;      /* hold() gave the lock back */
    int destroyed; /* the destructor ran */
    int exit;      /* set by the program: hold() calls NtTerminateProcess(NULL) */
};

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static pthread_key_t key;

static void destroy(void *value)
{
    struct state *state = value;

    os_unfair_lock_lock(&lock);
    __atomic_store_n(&state->destroyed, 1, __ATOMIC_SEQ_CST);
    os_unfair_lock_unlock(&lock);
}

static void create_key(void)
{
    pthread_key_create(&key, destroy);
}

static int hold(void *args)
{
    struct state *state = args;
    int i;

    pthread_once(&once, create_key);
    pthread_setspecific(key, state);
    os_unfair_lock_lock(&lock);
    __atomic_store_n(&state->inside, 1, __ATOMIC_SEQ_CST);
    for (i = 0; i < 30000 && !__atomic_load_n(&state->release, __ATOMIC_SEQ_CST); i++) usleep(1000);
    os_unfair_lock_unlock(&lock);
    __atomic_store_n(&state->left, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&state->exit, __ATOMIC_SEQ_CST))
    {
        int (*terminate)(void *, int) = (int (*)(void *, int))dlsym(RTLD_DEFAULT, "NtTerminateProcess");

        if (terminate) terminate(NULL, 42);
    }
    return 0;
}

/* What ntdll looks up in a unix library, an array of unixlib_entry_t in
 * Wine's include/wine/unixlib.h. */
__attribute__((visibility("default"))) int (*const __wine_unix_call_funcs[])(void *) = {hold};
