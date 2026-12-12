/* The unix library of smoke/unixcall.c, whose header says what the two are
 * for. bundle-wine.sh builds it for the host beside the program, which loads
 * it by its path and calls its functions as unix calls.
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
 * watch() starts two timers on the process's main thread, which runs the
 * Cocoa run loop as a thread without a TEB, and returns. One is a source on
 * the main dispatch queue, as winemac.drv's GCMouse handler is a block on
 * it, and ends the process with 3 when it runs on another thread. The other
 * is a timer of the main run loop that makes a server request, as
 * winemac.drv does for every mouse move from that thread.
 *
 * wait_main() waits for the main thread the two ways winemac.drv does, each
 * for at most a second, and says for each whether its block ran on the main
 * thread, on another, or not in time. quit_main() sends SIGQUIT to the main
 * thread, the signal that ends a thread of Wine's.
 *
 * slow_exit() registers an exit handler that sleeps for 600 ms, as macOS's
 * own handlers wait for system daemons: CoreAnalytics' waits for analyticsd
 * for up to 300 ms.
 *
 * The fields of struct state are those of the program's; each is written by
 * one side and read by the other.
 */
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <os/lock.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

struct state
{
    int inside;      /* hold() holds the lock */
    int release;     /* set by the program: hold() gives the lock back */
    int left;        /* hold() gave the lock back */
    int destroyed;   /* the destructor ran */
    int exit;        /* set by the program: hold() calls NtTerminateProcess(NULL) */
    int on_main;     /* blocks of the main queue that ran on the main thread */
    int calls;       /* server requests the run loop timer started */
    int returns;     /* server requests that returned to it */
    int status;      /* the status of the last one */
    int queue_wait;  /* wait_main() on the main queue: 1 ran on the main thread, 2 on another, 3 timed out */
    int source_wait; /* the same for a source of the main run loop */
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

static pthread_t main_thread;

/* Exits rather than crashes, so the test leaves no crash report. */
static void main_queue_block(void *arg)
{
    static const char msg[] = "unixhold: a main-queue block runs on a thread that is not the main thread\n";
    struct state *state = arg;

    if (!pthread_main_np())
    {
        write(2, msg, sizeof(msg) - 1);
        _exit(3);
    }
    main_thread = pthread_self();
    __atomic_add_fetch(&state->on_main, 1, __ATOMIC_SEQ_CST);
}

static int (*query)(void *, int, void *, unsigned int, unsigned int *);

/* NtQueryInformationProcess(GetCurrentProcess(), ProcessBasicInformation)
 * needs no TEB; the buffer has the size of PROCESS_BASIC_INFORMATION. */
static void request(CFRunLoopTimerRef timer, void *arg)
{
    struct state *state = arg;
    uint64_t info[6];
    int status;

    __atomic_add_fetch(&state->calls, 1, __ATOMIC_SEQ_CST);
    status = query((void *)~(uintptr_t)0, 0, info, sizeof(info), NULL);
    __atomic_store_n(&state->status, status, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&state->returns, 1, __ATOMIC_SEQ_CST);
}

static int watch(void *args)
{
    CFRunLoopTimerContext context = {0, args, NULL, NULL, NULL};
    dispatch_source_t source;
    CFRunLoopTimerRef timer;

    query = (int (*)(void *, int, void *, unsigned int, unsigned int *))dlsym(RTLD_DEFAULT,
                                                                             "NtQueryInformationProcess");
    if (!query) return 1;
    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_set_context(source, args);
    dispatch_source_set_event_handler_f(source, main_queue_block);
    dispatch_source_set_timer(source, dispatch_time(DISPATCH_TIME_NOW, 0), 10 * NSEC_PER_MSEC, NSEC_PER_MSEC);
    dispatch_resume(source);
    timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 0.01, 0, 0, request, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), timer, kCFRunLoopCommonModes);
    CFRelease(timer);
    return 0;
}

struct main_wait
{
    dispatch_semaphore_t done;
    int *result;
};

static void ran(void *arg)
{
    struct main_wait *wait = arg;
    int none = 0;

    __atomic_compare_exchange_n(wait->result, &none, pthread_main_np() ? 1 : 2, 0, __ATOMIC_SEQ_CST,
                                __ATOMIC_SEQ_CST);
    dispatch_semaphore_signal(wait->done);
}

/* A block or source that runs late signals its wait, so neither is freed. */
static void wait_for_block(struct main_wait *wait)
{
    int none = 0;

    if (dispatch_semaphore_wait(wait->done, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC)))
        __atomic_compare_exchange_n(wait->result, &none, 3, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

/* A block on the main queue, and a source of the main run loop that the
 * caller signals and wakes the loop for, as OnMainThread() does. */
static int wait_main(void *args)
{
    struct state *state = args;
    struct main_wait *queue = calloc(1, sizeof(*queue)), *source = calloc(1, sizeof(*source));
    CFRunLoopSourceContext context = {0};
    CFRunLoopSourceRef ref;

    if (!queue || !source) return 1;
    queue->done = dispatch_semaphore_create(0);
    queue->result = &state->queue_wait;
    dispatch_async_f(dispatch_get_main_queue(), queue, ran);
    wait_for_block(queue);

    source->done = dispatch_semaphore_create(0);
    source->result = &state->source_wait;
    context.info = source;
    context.perform = ran;
    ref = CFRunLoopSourceCreate(NULL, 0, &context);
    CFRunLoopAddSource(CFRunLoopGetMain(), ref, kCFRunLoopCommonModes);
    CFRunLoopSourceSignal(ref);
    CFRunLoopWakeUp(CFRunLoopGetMain());
    wait_for_block(source);
    return 0;
}

/* main_thread is set once a main-queue block ran */
static int quit_main(void *args)
{
    return pthread_kill(main_thread, SIGQUIT);
}

static void sleep_at_exit(void)
{
    usleep(600000);
}

static int slow_exit(void *args)
{
    return atexit(sleep_at_exit);
}

/* What ntdll looks up in a unix library, an array of unixlib_entry_t in
 * Wine's include/wine/unixlib.h. */
__attribute__((visibility("default"))) int (*const __wine_unix_call_funcs[])(void *) = {hold, watch, wait_main,
                                                                                        quit_main, slow_exit};
