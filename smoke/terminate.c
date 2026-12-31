/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that TerminateThread() does not leave a lock of
 * ntdll's unix side held that the rest of the process needs, nor a wait
 * registered with msync.
 *
 * The cases from memory on are about the memory of a terminated thread, see
 * below. Each other case runs rounds that create an event, start a thread
 * that uses it, terminate the thread once it runs, wait for it and close
 * both handles, so that the next round's event gets the same handle value.
 * The cases differ in what the thread does when it is terminated:
 *
 *   pulse      calls PulseEvent() in a loop
 *   wait       waits on the event
 *   wait-two   waits on the event and on one that stays open
 *   close      duplicates the event and closes the duplicate in a loop
 *   alertable  waits alertably on the event, an auto-reset one
 *   two-auto   waits on the event, an auto-reset one, and on one that
 *              stays open
 *   new-page   resets events in a loop, each on an msync page that the
 *              process has not mapped
 *   query      calls VirtualQuery() on a view of reserved pages in a loop
 *   create     creates and closes events of its own in a loop; runs only
 *              when named
 *
 * A terminated thread left its stacks and its TEB behind, and an i686 program
 * could start no thread any more after about 2000 of them (mach9 #542). Now
 * ntdll frees them when a later thread starts or ends, or at the next
 * TerminateThread(), unless something can still use them. It always keeps
 * those of the last 16 terminated threads, so a case that checks that a
 * stack stays terminates more threads than that before it looks:
 *
 *   memory         terminates threads that sleep, sleep alertably, wait on
 *                  an event or compute, with the exit codes 0, 1 and
 *                  0xc0000005. The wineserver gives its exit code to a thread
 *                  that waits in it, which natively only the alertable sleep
 *                  does, but under FEX every thread, suspended by then. Few of
 *                  the stacks may be left, and in the aarch64 and i686
 *                  programs the private memory may hardly grow. In the x86_64
 *                  one it grows, by the heap FEX keeps for each thread.
 *   many           terminates more threads than the address space of an i686
 *                  program has room for stacks, with exit code 1; only in
 *                  that program
 *   queued         terminates threads that wait for a critical section or an
 *                  SRW lock. Wine queues the waiters in a list of entries on
 *                  their stacks, so the stack must stay, and releasing the
 *                  lock after other threads ran must work.
 *   once           terminates threads that wait for another one to finish an
 *                  InitOnceBeginInitialize(), queued in the same way
 *   overlapped     terminates threads with a pending overlapped read whose
 *                  OVERLAPPED is on their stack, which must stay
 *   fiber          terminates threads that run a fiber. DeleteFiber() of it
 *                  then frees its stack, which must still be there.
 *   message        terminates threads in GetMessage(). Wine keeps the
 *                  stack of a thread in any call of win32u, as the receiver
 *                  of a sent message can read the sender's.
 *   callback       terminates threads that compute in a window procedure,
 *                  which such a call of win32u runs, before the procedure
 *                  makes any system call
 *   crash          ends threads by a second stack overflow, which ntdll's
 *                  unix side treats as a crash of its own. The stack must
 *                  stay. Only in the aarch64 program.
 *   random         keeps threads that compute, sleep, query memory, close
 *                  handles or pulse an event, checking a pattern on their
 *                  stacks, and terminates and replaces them at random
 *                  moments, native ones also while they start and others
 *                  also before they start. No pattern may change.
 *   other-process  lets a child process terminate threads, which FEX does not
 *                  get to know. Their stacks must go too. A TerminateThread()
 *                  of such a thread once a new one has its TEB must not touch
 *                  the new thread's FEX state.
 *
 *   unix-call      terminates threads that read the clock with a unix call in
 *                  a loop, while other threads handle page faults and one
 *                  computes. None of those may end, and the computing one must
 *                  still stop for SuspendThread(). ntdll left the unix call
 *                  with longjmp(), which on macOS sets the signal mask of all
 *                  threads: they had SIGUSR1 and SIGUSR2 blocked from then on.
 *                  An x86_64 thread that continued from an exception ended,
 *                  and GetThreadContext() of a suspended thread did not return
 *                  (mach9 #737).
 *
 * The threads of random that query memory take ntdll's virtual_mutex in a
 * loop, and the main thread needs it to start a thread and to free one. On an
 * idle Mac it can wait long for it: 2000 rounds of the native program took 3
 * to 57 seconds in 10 runs on an M5 Max, and on a busy one the first rounds
 * did not end within 30 seconds. So these threads pause between queries once
 * a round takes over ROUND_TIME, and random stops after RANDOM_TIME with the
 * rounds it has. It fails if those are fewer than RANDOM_MIN_ROUNDS. How
 * often the native one failed with a fault put into ntdll, in runs that took
 * a few seconds:
 *
 *   memory freed at once, while the thread ends  12 of 15, 9 by round 500
 *   a stack freed a second time later            14 of 14, 11 by round 500
 *   memory freed whatever the thread was doing   0 of 15; queued, once,
 *                                                overlapped, fiber, message
 *                                                and callback each 5 of 5
 *
 * msync registers a wait on several objects, and an alertable wait, with
 * the wineserver and raises a waiter count in each object's shared memory.
 * A thread killed in such a wait left both behind (mach9 #132), and every
 * later signal of the object sent the wineserver a message. An auto-reset
 * event also counts the threads that wait on it, so that two sets in a row
 * release two of them (mach9 #438). In alertable and two-auto the main
 * thread therefore lets the thread fall asleep in its wait before it
 * terminates it, and then checks the event:
 *
 *   - Two sets release one later wait, not two: the event does not count the
 *     dead thread.
 *   - SetEvent() and ResetEvent() take as long as on an event that no thread
 *     ever waited on: no wait is registered. Nothing but the time of the
 *     message to the wineserver shows that, and how long that is depends on
 *     the machine and on what else runs. So they are timed on a third event
 *     as well, which a suspended thread waits on alertably: that wait stays
 *     registered, but the event does not count the thread, which is what a
 *     dead thread leaves behind. Many short samples of the three take turns,
 *     and the check fails when over two thirds of those on the event are
 *     closer to the one with the waiter than to the unused one. Without
 *     msync no wait is registered, and all three take the same time.
 *   - A second thread waits on the event alone, and the main thread suspends
 *     it, pulses the event and resumes it: its wait must not return. A thread
 *     does not wait while it is suspended, so it misses the pulse.
 *
 * The kill is asynchronous: the wait for the terminated thread ends when the
 * wineserver marks it dead, before the thread has handled the signal and
 * taken its wait back, and a busy machine can slow any of the timed calls. A
 * round therefore counts as failed only when each of WAIT_TRIES tries, with
 * pauses between them, fails. A very busy machine may so miss a wait that
 * was left behind, but must not report one that was not. With
 * msync_abort_thread() taken out of ntdll, at least 58 of 60 samples were
 * closer to the event with the waiter on an idle Mac. With four busy
 * processes, and all of it at background priority, every run still failed,
 * some only in a later round. With the function at most 12 samples were
 * closer to it, also under that load.
 *
 * A thread that the wineserver kills while it is in a server call under
 * ntdll's fd_cache_mutex died with the mutex held, and the next thread that
 * closed a handle or used one that was not cached waited for ever. close
 * puts the thread into such a call directly, in CloseHandle(). The other
 * cases got there through a second defect: a thread killed inside a call on
 * the event, or while it waits on it, keeps its reference on the handle's
 * entry in ntdll's cache of sync objects (mach9 #137). Every call on a later
 * handle with that value asked the wineserver under that mutex; now such a
 * handle is cached in a spare entry. pulse checks that: from its second
 * round on, the main thread times ResetEvent() on the round's event against
 * the event that stays open, and a round counts as uncached when the
 * fastest of three batches is over 12 times as slow and over 3 us per call.
 * Measured per round: an uncached call costs 25 to 3000 times a cached one
 * (9 us and more), a cached one at most 3.5 times under FEX and 13 times
 * natively, but at most 2.3 us under FEX and 0.2 us natively, with 8 copies
 * at once, also in the background. A machine that is slower slows both
 * events alike, so the ratio holds. The case fails when more than a quarter
 * of the 300 rounds are uncached; without the spare entries nearly all of
 * them are.
 *
 * All cases but create, many outside the i686 program and crash outside the
 * aarch64 one run in order, or just those named on the command line. Each
 * prints its name first. A lock left held shows as a hang, which the caller's
 * time limit ends; the last line then names the case. There is no watchdog
 * thread, as in fex.c.
 *
 * Without the unlock of fd_cache_mutex the native program hangs in close,
 * with msync on and with WINEMSYNC=0, and without the spare entries also in
 * pulse, wait and wait-two with msync on. The i686 and x86_64 programs fail
 * in no case without it, so there they only guard against a regression.
 * The hang in close was seen before the wineserver gave a terminated thread
 * up to a second to end (end_thread() in server/thread.c). The thread now
 * finishes its server call and unlocks the mutex itself, and close, query and
 * random pass in the native program without the unlock of fd_cache_mutex or
 * of virtual_mutex, so there, too, they guard against a regression.
 *
 * While a thread can be terminated, no case may allocate or free on ntdll's
 * unix side with the server signals unblocked: a thread killed inside
 * malloc leaves a lock of libmalloc held, and the next thread that
 * allocates aborts the process (mach9 #147, #151). close therefore reaches
 * only NtDuplicateObject() and NtClose() (dlls/ntdll/unix/server.c).
 * Without DUPLICATE_CLOSE_SOURCE, NtDuplicateObject() only sends a
 * dup_handle request, with those signals blocked. NtClose() takes
 * fd_cache_mutex in an uninterrupted section, which blocks them too, and
 * in it calls remove_fd_from_cache() and close_inproc_sync()
 * (dlls/ntdll/unix/sync.c; the duplicate is never
 * cached, and a release_inproc_sync() that drops the last reference calls
 * msync_close(), which builds its message on the stack) and sends a
 * close_handle request; none of them allocates. Outside the section the
 * thread runs kernelbase's DuplicateHandle() and CloseHandle(), which
 * allocate nothing either. create keeps the old shape of close for mach9
 * #138: NtCreateEvent() allocates the object attributes with malloc while
 * the signals are unblocked (wine_server_alloc_object_attributes()), so a
 * kill there aborts the process now and then. The bundle step does not
 * run it.
 *
 * A thread killed in a server call under ntdll's virtual_mutex died with
 * that mutex held in the same way, and every later allocation, mapping or
 * protection change of the process waited for ever (mach9 #138).
 * VirtualQuery() of a view of a section of reserved pages asks the
 * wineserver for the committed ranges under the mutex, and allocates
 * nothing, so query puts its thread there. Only the native program can
 * fail in it: FEX suspends a thread before it is killed, and the suspend
 * signal waits until the thread leaves the section, so in the i686 and
 * x86_64 programs query only guards against a regression.
 *
 * The first thread of a process that uses an msync object on a page the
 * process has not mapped maps the page under ntdll's shm_addrs_lock. That
 * lock was taken with the signals unblocked, and a thread killed with it
 * held left it held: the next thread that mapped a page aborted the process
 * (mach9 #138). new-page puts its thread there, on one new page after the
 * other, for as many rounds as it has pages; once they are used up, its
 * thread sleeps. In the other cases the main thread resets each event,
 * those that stay open included, before a thread uses it, and the thread
 * of alertable gets its alert object, a new one, before it says that it
 * runs, so that they check only what they are there for.
 *
 * The threads say when they run before they are terminated: terminating a
 * thread that has just started can leave the loader lock of the x86 code
 * held under FEX, which is not what this program checks. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#define ROUNDS 300
/* the rounds of the cases that sleep before the kill and check the event */
#define WAIT_ROUNDS 10
/* the tries of a check that fails, and the ms between them */
#define WAIT_TRIES 10
#define WAIT_PAUSE 50
/* the calls of a batch of reset_ticks() */
#define RESET_CALLS 64
/* the samples measure_wait_cost() takes of each event, and the calls in one */
#define COST_SAMPLES 60
#define COST_CALLS 16
/* an msync slot takes 16 bytes of a 16K page */
#define PAGE_SLOTS 1024
#define NEW_PAGES 32

static volatile LONG started;
static HANDLE other_event, other_auto_event, unused_event;
/* an event with a suspended waiter, see start_suspended_waiter() */
static HANDLE waited_event, waited_thread;
static HANDLE fillers[NEW_PAGES * PAGE_SLOTS];
/* the thread that sets started stores the allocation base of its stack here */
static void *volatile stack_base;
static volatile LONG next_page;
static void *reserve_view;

static unsigned int rng = 0x2545f491;

static unsigned int next_random(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static DWORD WINAPI pulse_thread(void *arg)
{
    InterlockedExchange(&started, 1);
    for (;;) PulseEvent(arg);
    return 0;
}

static DWORD WINAPI wait_thread(void *arg)
{
    InterlockedExchange(&started, 1);
    for (;;) WaitForSingleObject(arg, INFINITE);
    return 0;
}

static DWORD WINAPI wait_two_thread(void *arg)
{
    HANDLE handles[2] = { arg, other_event };

    InterlockedExchange(&started, 1);
    for (;;) WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    return 0;
}

static DWORD WINAPI close_thread(void *arg)
{
    HANDLE dup;

    InterlockedExchange(&started, 1);
    for (;;)
    {
        if (DuplicateHandle(GetCurrentProcess(), arg, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS))
            CloseHandle(dup);
    }
    return 0;
}

static DWORD WINAPI alertable_thread(void *arg)
{
    /* gets the thread's alert object and maps its page */
    WaitForSingleObjectEx(arg, 0, TRUE);
    InterlockedExchange(&started, 1);
    for (;;) WaitForSingleObjectEx(arg, INFINITE, TRUE);
    return 0;
}

static DWORD WINAPI two_auto_thread(void *arg)
{
    HANDLE handles[2] = { arg, other_auto_event };

    InterlockedExchange(&started, 1);
    for (;;) WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    return 0;
}

static DWORD WINAPI new_page_thread(void *arg)
{
    LONG page;

    InterlockedExchange(&started, 1);
    while ((page = InterlockedIncrement(&next_page) - 1) < NEW_PAGES)
        ResetEvent(fillers[page * PAGE_SLOTS]);
    for (;;) Sleep(INFINITE);
    return 0;
}

static DWORD WINAPI query_thread(void *arg)
{
    MEMORY_BASIC_INFORMATION info;

    InterlockedExchange(&started, 1);
    for (;;) VirtualQuery(reserve_view, &info, sizeof(info));
    return 0;
}

static DWORD WINAPI create_thread(void *arg)
{
    InterlockedExchange(&started, 1);
    for (;;) CloseHandle(CreateEventA(NULL, TRUE, FALSE, NULL));
    return 0;
}

/* Events that no thread uses before new-page, PAGE_SLOTS for each of its
 * pages. The wineserver gives a new object the lowest free msync slot, so
 * fillers[i * PAGE_SLOTS] are on pages of their own, which the process has
 * not mapped. They stay open until the process exits. */
static int create_fillers(void)
{
    unsigned int i;

    for (i = 0; i < NEW_PAGES * PAGE_SLOTS; i++)
        if (!(fillers[i] = CreateEventA(NULL, TRUE, FALSE, NULL))) return 0;
    return 1;
}

/* a view of a section of reserved pages, whose committed ranges only the
 * wineserver knows */
static int map_reserve_view(void)
{
    HANDLE section;

    if (!(section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE, 0, 0x10000, NULL)))
        return 0;
    reserve_view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0);
    CloseHandle(section);
    return reserve_view != NULL;
}

/* the threads memory terminates, and those before it starts to count */
#define MEMORY_THREADS 400
#define MEMORY_WARMUP 60
/* the stacks that may be left of all terminated threads: those of the last 16,
 * and a few of threads that are still ending */
#define MEMORY_STACKS 20
#ifdef __x86_64__
#define MEMORY_GROWTH MAXLONG_PTR  /* FEX keeps a heap for each thread */
#else
#define MEMORY_GROWTH (8 << 20)
#endif
#define MANY_THREADS 3000
/* how often to look for the memory of threads that may still be ending, every 50 ms */
#define END_TRIES 20
/* the ms for a thread to get from its last step that shows into its wait */
#define SETTLE_TIME 20
/* the threads each case terminates whose stacks have to stay */
#define KEPT_ROUNDS 10
/* more than MEMORY_STACKS */
#define OTHER_THREADS 28
#define RANDOM_THREADS 8
/* a thread takes FEX several times as long to start */
#ifdef __aarch64__
#define RANDOM_ROUNDS 2000
#else
#define RANDOM_ROUNDS 300
#endif
/* random ends early after this many ms, and fails if it ran fewer rounds */
#define RANDOM_TIME 20000
#define RANDOM_MIN_ROUNDS 20
/* the ms after which the threads that query memory give way to the round */
#define ROUND_TIME 100

static void set_started(void)
{
    MEMORY_BASIC_INFORMATION info = { 0 };

    VirtualQuery(&info, &info, sizeof(info));
    stack_base = info.AllocationBase;
    InterlockedExchange(&started, 1);
}

static DWORD WINAPI sleep_thread(void *arg)
{
    set_started();
    for (;;) Sleep(INFINITE);
    return 0;
}

static DWORD WINAPI alertable_sleep_thread(void *arg)
{
    set_started();
    for (;;) SleepEx(INFINITE, TRUE);
    return 0;
}

static DWORD WINAPI event_thread(void *arg)
{
    set_started();
    for (;;) WaitForSingleObject(other_event, INFINITE);
    return 0;
}

static volatile LONG counter, stop_counting;

static DWORD WINAPI count_thread(void *arg)
{
    set_started();
    while (!stop_counting) counter++;
    return 0;
}

/* overwrites what an earlier thread left on the same stack */
static DWORD WINAPI scribble_thread(void *arg)
{
    volatile char buffer[0x8000];
    unsigned int i;

    for (i = 0; i < sizeof(buffer); i++) buffer[i] = 0xcc;
    set_started();
    return 0;
}

static HANDLE start_thread(LPTHREAD_START_ROUTINE proc, void *arg)
{
    HANDLE thread;

    started = 0;
    if (!(thread = CreateThread(NULL, 0, proc, arg, 0, NULL)))
    {
        printf("wine-build smoke test: %s failed: CreateThread error %lu\n", ARCH, GetLastError());
        return NULL;
    }
    while (!started) YieldProcessor();
    return thread;
}

static void terminate_thread_with(HANDLE thread, DWORD code)
{
    TerminateThread(thread, code);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

static void terminate_thread(HANDLE thread)
{
    terminate_thread_with(thread, 0);
}

/* a thread that runs to its end; ntdll frees terminated threads meanwhile */
static int run_thread(void)
{
    HANDLE thread = start_thread(scribble_thread, NULL);

    if (!thread) return 0;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return 1;
}

static int is_allocated(void *base)
{
    MEMORY_BASIC_INFORMATION info;

    return VirtualQuery(base, &info, sizeof(info)) && info.State != MEM_FREE && info.AllocationBase == base;
}

/* whether the stack of a terminated thread is still there and given to no
 * later thread, once ntdll has freed those it would free */
static int stack_kept(void *base)
{
    HANDLE thread;
    int i;

    for (i = 0; i < MEMORY_STACKS; i++)
    {
        if (!(thread = start_thread(sleep_thread, NULL)) || stack_base == base) return 0;
        terminate_thread(thread);
    }
    Sleep(5);
    if (!run_thread() || stack_base == base) return 0;
    return is_allocated(base);
}

static ULONG_PTR private_memory(void)
{
    MEMORY_BASIC_INFORMATION info;
    ULONG_PTR total = 0;
    char *addr = NULL;

    while (VirtualQuery(addr, &info, sizeof(info)))
    {
        if (info.State != MEM_FREE && info.Type == MEM_PRIVATE) total += info.RegionSize;
        if ((ULONG_PTR)info.BaseAddress + info.RegionSize <= (ULONG_PTR)addr) break;
        addr = (char *)info.BaseAddress + info.RegionSize;
    }
    return total;
}

/* how many of the stacks are left, and with which exit codes their threads
 * were terminated */
static int count_left(void **bases, int left_by_code[3])
{
    int i, j, left = 0;

    memset(left_by_code, 0, 3 * sizeof(*left_by_code));
    for (i = 0; i < MEMORY_THREADS; i++)
    {
        /* the last thread that had the stack */
        for (j = i + 1; j < MEMORY_THREADS; j++) if (bases[j] == bases[i]) break;
        if (j < MEMORY_THREADS || !is_allocated(bases[i])) continue;
        left++;
        left_by_code[(i + MEMORY_WARMUP) / 4 % 3]++;
    }
    return left;
}

static int run_memory(void)
{
    static const LPTHREAD_START_ROUTINE procs[] = { sleep_thread, alertable_sleep_thread, event_thread, count_thread };
    static const DWORD codes[] = { 0, 1, 0xc0000005 };
    static void *bases[MEMORY_THREADS];
    int left_by_code[3];
    ULONG_PTR before = 0;
    LONG_PTR growth;
    HANDLE thread;
    int i, left, tries;

    for (i = -MEMORY_WARMUP; i < MEMORY_THREADS; i++)
    {
        if (!i) before = private_memory();
        if (!(thread = start_thread(procs[(i + MEMORY_WARMUP) % 4], NULL))) return 0;
        if (i >= 0) bases[i] = stack_base;
        /* each kind of thread with each exit code */
        terminate_thread_with(thread, codes[(i + MEMORY_WARMUP) / 4 % 3]);
    }
    /* the last threads may still be ending */
    for (tries = 0; tries < END_TRIES; tries++)
    {
        Sleep(50);
        if (!run_thread()) return 0;
        growth = private_memory() - before;
        left = count_left(bases, left_by_code);
        if (left <= MEMORY_STACKS && growth <= MEMORY_GROWTH) break;
    }
    printf("wine-build smoke test: %s memory: %d stacks left and %ld KB more private memory after %d threads\n",
           ARCH, left, (long)(growth / 1024), MEMORY_THREADS);
    if (left > MEMORY_STACKS)
    {
        printf("wine-build smoke test: %s memory failed: terminated threads left their stacks, %d with exit code 0,"
               " %d with 1, %d with 0xc0000005\n", ARCH, left_by_code[0], left_by_code[1], left_by_code[2]);
        return 0;
    }
    if (growth > MEMORY_GROWTH)
    {
        printf("wine-build smoke test: %s memory failed: terminated threads left memory\n", ARCH);
        return 0;
    }
    return 1;
}

static int run_many(void)
{
    HANDLE thread;
    int i;

    for (i = 0; i < MANY_THREADS; i++)
    {
        if (!(thread = start_thread(sleep_thread, NULL)))
        {
            printf("wine-build smoke test: %s many failed: no thread after %d terminated ones\n", ARCH, i);
            return 0;
        }
        terminate_thread_with(thread, 1);
    }
    return 1;
}

/* Terminates a thread of proc and returns whether its stack stays. If the
 * thread waits for a lock, that is lock_size bytes at arg, and the thread is
 * terminated once they show a waiter: before that nothing uses its stack. */
static int terminate_and_look(LPTHREAD_START_ROUTINE proc, void *arg, SIZE_T lock_size)
{
    char lock[sizeof(CRITICAL_SECTION)];
    HANDLE thread;
    void *base;

    if (lock_size) memcpy(lock, arg, lock_size);
    if (!(thread = start_thread(proc, arg))) return 0;
    base = stack_base;
    while (lock_size && !memcmp(lock, arg, lock_size)) Sleep(1);
    Sleep(SETTLE_TIME);
    terminate_thread(thread);
    return stack_kept(base);
}

/* as terminate_and_look(), for a stack that has to stay each time */
static int terminate_kept(const char *name, LPTHREAD_START_ROUTINE proc, void *arg, SIZE_T lock_size)
{
    if (terminate_and_look(proc, arg, lock_size)) return 1;
    printf("wine-build smoke test: %s %s failed: the stack was freed\n", ARCH, name);
    return 0;
}

static DWORD WINAPI critical_section_thread(void *arg)
{
    set_started();
    EnterCriticalSection(arg);
    return 0;
}

static DWORD WINAPI srw_lock_thread(void *arg)
{
    set_started();
    AcquireSRWLockExclusive(arg);
    return 0;
}

static int run_queued(void)
{
    /* the terminated waiter stays counted in the lock, so each round has one;
     * apart from each other, as ntdll has one queue for every 16 bytes */
    static struct
    {
        CRITICAL_SECTION section;
        char pad1[16];
        SRWLOCK lock;
        char pad2[16];
    } rounds[KEPT_ROUNDS];
    int i, freed_section = 0, freed_lock = 0;

    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        CRITICAL_SECTION *section = &rounds[i].section;
        SRWLOCK *lock = &rounds[i].lock;

        InitializeCriticalSection(section);
        EnterCriticalSection(section);
        AcquireSRWLockExclusive(lock);
        /* a lock whose waiter lost its stack stays held, as its release may
         * look for the waiter there */
        if (terminate_and_look(critical_section_thread, section, sizeof(*section))) LeaveCriticalSection(section);
        else freed_section++;
        if (terminate_and_look(srw_lock_thread, lock, sizeof(*lock))) ReleaseSRWLockExclusive(lock);
        else freed_lock++;
    }
    /* the lock shows a waiter shortly before that is in the queue, and until it
     * is there its stack may go */
    if (freed_section <= KEPT_ROUNDS / 2 && freed_lock <= KEPT_ROUNDS / 2) return 1;
    printf("wine-build smoke test: %s queued failed: %d and %d of %d stacks were freed\n", ARCH, freed_section,
           freed_lock, KEPT_ROUNDS);
    return 0;
}

static DWORD WINAPI once_thread(void *arg)
{
    BOOL pending;

    set_started();
    InitOnceBeginInitialize(arg, 0, &pending, NULL);
    return 0;
}

static int run_once(void)
{
    /* never completed, as that would wait for the terminated waiter */
    static INIT_ONCE once[KEPT_ROUNDS];
    BOOL pending;
    int i;

    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        InitOnceBeginInitialize(&once[i], 0, &pending, NULL);
        /* ntdll counts the waiter before it changes the INIT_ONCE */
        if (!terminate_kept("once", once_thread, &once[i], sizeof(once[i]))) return 0;
    }
    return 1;
}

static DWORD WINAPI overlapped_thread(void *arg)
{
    OVERLAPPED overlapped = { 0 };
    char buffer[16];

    ReadFile(arg, buffer, sizeof(buffer), NULL, &overlapped);
    set_started();
    for (;;) Sleep(INFINITE);
    return 0;
}

static int run_overlapped(void)
{
    HANDLE pipe, client;
    DWORD written;
    int i;

    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        pipe = CreateNamedPipeA("\\\\.\\pipe\\mach9-terminate", PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                PIPE_TYPE_BYTE, 1, 64, 64, 0, NULL);
        client = CreateFileA("\\\\.\\pipe\\mach9-terminate", GENERIC_READ | GENERIC_WRITE, 0, NULL,
                             OPEN_EXISTING, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE || client == INVALID_HANDLE_VALUE)
        {
            printf("wine-build smoke test: %s overlapped failed: no pipe, error %lu\n", ARCH, GetLastError());
            return 0;
        }
        if (!terminate_kept("overlapped", overlapped_thread, pipe, 0)) return 0;
        WriteFile(client, "mach9", 5, &written, NULL);
        CloseHandle(client);
        CloseHandle(pipe);
    }
    return 1;
}

static void *volatile fiber;

static void WINAPI fiber_proc(void *arg)
{
    set_started();
    for (;;) Sleep(INFINITE);
}

static DWORD WINAPI fiber_thread(void *arg)
{
    ConvertThreadToFiber(NULL);
    fiber = CreateFiber(0, fiber_proc, NULL);
    SwitchToFiber(fiber);
    return 0;
}

static int run_fiber(void)
{
    int i;

    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        if (!terminate_kept("fiber", fiber_thread, NULL, 0)) return 0;
        DeleteFiber(fiber);
    }
    return 1;
}

/* user32 is loaded only for message and callback, so that no other case runs
 * with it */
static BOOL (WINAPI *get_message)(MSG *, HWND, UINT, UINT);
static BOOL (WINAPI *peek_message)(MSG *, HWND, UINT, UINT, UINT);
static BOOL (WINAPI *post_thread_message)(DWORD, UINT, WPARAM, LPARAM);

static DWORD WINAPI message_thread(void *arg)
{
    MSG msg;

    peek_message(&msg, NULL, 0, 0, PM_NOREMOVE);
    set_started();
    while (get_message(&msg, NULL, 0, 0)) {}
    return 0;
}

static int run_message(void)
{
    HMODULE user32 = LoadLibraryA("user32.dll");
    HANDLE thread;
    void *base;
    DWORD tid;
    int i, freed = 0;

    get_message = (void *)GetProcAddress(user32, "GetMessageA");
    peek_message = (void *)GetProcAddress(user32, "PeekMessageA");
    post_thread_message = (void *)GetProcAddress(user32, "PostThreadMessageA");
    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        if (!(thread = start_thread(message_thread, NULL))) return 0;
        base = stack_base;
        tid = GetThreadId(thread);
        Sleep(SETTLE_TIME);
        terminate_thread(thread);
        post_thread_message(tid, WM_USER, 0, 0);
        freed += !stack_kept(base);
    }
    /* nothing shows that a thread is in GetMessage(), and before it is there
     * its stack may go */
    if (freed <= KEPT_ROUNDS / 2) return 1;
    printf("wine-build smoke test: %s message failed: %d of %d stacks were freed\n", ARCH, freed, KEPT_ROUNDS);
    return 0;
}

static HWND (WINAPI *create_window)(DWORD, const char *, const char *, DWORD, int, int, int, int, HWND, HMENU,
                                    HINSTANCE, void *);

static LRESULT CALLBACK callback_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    InterlockedExchange(&started, 1);
    for (;;) counter++;
    return 0;
}

static DWORD WINAPI callback_thread(void *arg)
{
    MEMORY_BASIC_INFORMATION info = { 0 };

    VirtualQuery(&info, &info, sizeof(info));
    stack_base = info.AllocationBase;
    create_window(0, "mach9-terminate", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    return 0;
}

static int run_callback(void)
{
    WNDCLASSA class = { .lpfnWndProc = callback_proc, .lpszClassName = "mach9-terminate" };
    HMODULE user32 = LoadLibraryA("user32.dll");
    ATOM (WINAPI *register_class)(const WNDCLASSA *) = (void *)GetProcAddress(user32, "RegisterClassA");
    int i;

    create_window = (void *)GetProcAddress(user32, "CreateWindowExA");
    if (!register_class(&class))
    {
        printf("wine-build smoke test: %s callback failed: RegisterClass error %lu\n", ARCH, GetLastError());
        return 0;
    }
    for (i = 0; i < KEPT_ROUNDS; i++) if (!terminate_kept("callback", callback_thread, NULL, 0)) return 0;
    return 1;
}

/* takes the first stack overflow, so that the thread runs on into the second */
static LONG CALLBACK overflow_handler(EXCEPTION_POINTERS *ptrs)
{
    if (ptrs->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static __attribute__((noinline)) int overflow(unsigned int depth, volatile char *caller)
{
    volatile char buffer[1024];

    buffer[0] = *caller;
    if (!depth) return 0;
    return overflow(depth - 1, buffer) + buffer[0];
}

static DWORD WINAPI crash_thread(void *arg)
{
    volatile char buffer[1] = { 0 };

    set_started();
    return overflow(~0u, buffer);
}

static int run_crash(void)
{
    void *handler = AddVectoredExceptionHandler(1, overflow_handler), *base;
    HANDLE thread;
    int i;

    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        if (!(thread = start_thread(crash_thread, NULL))) return 0;
        base = stack_base;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        if (!stack_kept(base))
        {
            printf("wine-build smoke test: %s crash failed: the stack was freed\n", ARCH);
            return 0;
        }
    }
    RemoveVectoredExceptionHandler(handler);
    return 1;
}

static volatile LONG corrupted;
static volatile DWORD round_start;

static DWORD WINAPI random_thread(void *arg)
{
    volatile unsigned int pattern[1024];
    unsigned int kind = (ULONG_PTR)arg % 5, i, seed = GetCurrentThreadId() * 0x9e3779b9;
    MEMORY_BASIC_INFORMATION info;
    HANDLE dup;

    for (i = 0; i < 1024; i++) pattern[i] = seed + i;
    InterlockedExchange(&started, 1);
    for (;;)
    {
        for (i = 0; i < 1024; i++) if (pattern[i] != seed + i) InterlockedExchange(&corrupted, 1);
        switch (kind)
        {
        case 0: break;
        case 1: Sleep(1); break;
        case 2:
            VirtualQuery(reserve_view, &info, sizeof(info));
            if (GetTickCount() - round_start > ROUND_TIME) Sleep(1);
            break;
        case 3:
            if (DuplicateHandle(GetCurrentProcess(), other_event, GetCurrentProcess(), &dup, 0, FALSE,
                                DUPLICATE_SAME_ACCESS))
                CloseHandle(dup);
            break;
        case 4: PulseEvent(other_event); break;
        }
    }
    return 0;
}

/* How random starts the threads it terminates at once. Terminated with the
 * loader lock held, a thread would block every later one. A native thread
 * starts without the loader (THREAD_CREATE_FLAGS_SKIP_THREAD_ATTACH and
 * THREAD_CREATE_FLAGS_SKIP_LOADER_INIT). A thread for x86 code needs it, to
 * set up FEX, so there it stays suspended
 * (THREAD_CREATE_FLAGS_CREATE_SUSPENDED). */
#ifdef __aarch64__
#define START_FLAGS 0x22
#else
#define START_FLAGS 0x1
#endif

static LONG (WINAPI *create_thread_ex)(HANDLE *, ACCESS_MASK, void *, HANDLE, void *, void *, ULONG, ULONG_PTR,
                                       SIZE_T, SIZE_T, void *);

static int run_random(void)
{
    HANDLE threads[RANDOM_THREADS] = { 0 };
    volatile unsigned int spin;
    unsigned int i, n;
    ULONGLONG start;
    LONG status;
    int at_start;

    if (!reserve_view && !map_reserve_view()) return 0;
    create_thread_ex = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtCreateThreadEx");
    start = GetTickCount64();
    for (i = 0; i < RANDOM_ROUNDS; i++)
    {
        if (GetTickCount64() - start >= RANDOM_TIME) break;
        round_start = GetTickCount();
        n = next_random() % RANDOM_THREADS;
        if (threads[n]) terminate_thread_with(threads[n], next_random() % 2);
        at_start = !(next_random() % 4);
        started = 0;
        status = create_thread_ex(&threads[n], THREAD_ALL_ACCESS, NULL, GetCurrentProcess(), random_thread,
                                  (void *)(ULONG_PTR)next_random(), at_start ? START_FLAGS : 0, 0, 0, 0,
                                  NULL);
        if (status)
        {
            printf("wine-build smoke test: %s random failed: NtCreateThreadEx error %lx\n", ARCH, status);
            return 0;
        }
        if (at_start)
        {
            for (spin = next_random() % 20000; spin; spin--) YieldProcessor();
            terminate_thread(threads[n]);
            threads[n] = NULL;
        }
        else while (!started) YieldProcessor();
        if (corrupted)
        {
            printf("wine-build smoke test: %s random failed: a stack changed in round %u\n", ARCH, i);
            return 0;
        }
    }
    round_start = GetTickCount();
    for (n = 0; n < RANDOM_THREADS; n++) if (threads[n]) terminate_thread(threads[n]);
    printf("wine-build smoke test: %s random ran %u rounds in %u ms\n", ARCH, i,
           (unsigned int)(GetTickCount64() - start));
    if (i >= RANDOM_MIN_ROUNDS) return 1;
    printf("wine-build smoke test: %s random failed: too few rounds to check anything\n", ARCH);
    return 0;
}

/* the child of run_other_process(): terminates the threads whose handles it
 * inherited */
static int terminate_inherited(int argc, char **argv)
{
    int i;

    for (i = 2; i < argc; i++)
        if (!TerminateThread((HANDLE)(ULONG_PTR)strtoul(argv[i], NULL, 16), 0)) return 1;
    return 0;
}

static int run_other_process(void)
{
    char path[MAX_PATH], cmdline[MAX_PATH + 32 + 12 * OTHER_THREADS];
    HANDLE threads[OTHER_THREADS], counting;
    void *bases[OTHER_THREADS], *counting_base;
    STARTUPINFOA startup = { sizeof(startup) };
    PROCESS_INFORMATION child;
    DWORD code;
    LONG count;
    int i, tries, left;

    GetModuleFileNameA(NULL, path, sizeof(path));
    sprintf(cmdline, "\"%s\" --terminate", path);
    for (i = 0; i < OTHER_THREADS; i++)
    {
        if (!(threads[i] = start_thread(sleep_thread, NULL))) return 0;
        bases[i] = stack_base;
        SetHandleInformation(threads[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        sprintf(cmdline + strlen(cmdline), " %lx", (unsigned long)(ULONG_PTR)threads[i]);
    }
    if (!CreateProcessA(path, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &child))
    {
        printf("wine-build smoke test: %s other-process failed: CreateProcess error %lu\n", ARCH, GetLastError());
        return 0;
    }
    WaitForSingleObject(child.hProcess, INFINITE);
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    CloseHandle(child.hThread);
    if (code)
    {
        printf("wine-build smoke test: %s other-process failed: the child ended with %lu\n", ARCH, code);
        return 0;
    }
    WaitForMultipleObjects(OTHER_THREADS, threads, TRUE, INFINITE);
    Sleep(50);

    /* ntdll frees the oldest, and the thread that counts gets the TEB of one */
    counter = stop_counting = 0;
    if (!(counting = start_thread(count_thread, NULL))) return 0;
    counting_base = stack_base;
    for (tries = 0; tries < END_TRIES; tries++)
    {
        for (i = left = 0; i < OTHER_THREADS; i++) if (bases[i] != counting_base && is_allocated(bases[i])) left++;
        if (left <= MEMORY_STACKS) break;
        Sleep(50);
        if (!run_thread()) return 0;
    }
    for (i = 0; i < OTHER_THREADS; i++)
    {
        TerminateThread(threads[i], 0);
        CloseHandle(threads[i]);
    }
    /* long enough for a wait of the thread's suspend, which it must survive */
    SuspendThread(counting);
    ResumeThread(counting);
    count = counter;
    for (i = 0; i < 10000 && counter == count; i++) Sleep(1);
    if (counter == count)
    {
        printf("wine-build smoke test: %s other-process failed: the new thread stopped\n", ARCH);
        return 0;
    }
    stop_counting = 1;
    WaitForSingleObject(counting, INFINITE);
    CloseHandle(counting);
    if (left > MEMORY_STACKS)
    {
        printf("wine-build smoke test: %s other-process failed: %d of %d threads left their stacks\n", ARCH, left,
               OTHER_THREADS);
        return 0;
    }
    return run_thread();
}

#ifdef __i386__
#define MANY_BY_DEFAULT 1
#else
#define MANY_BY_DEFAULT 0
#endif
#ifdef __aarch64__
#define CRASH_BY_DEFAULT 1
#else
#define CRASH_BY_DEFAULT 0
#endif

#define UNIX_CALL_ROUNDS 200
#define FAULT_THREADS 3

static LONGLONG (WINAPI *pRtlGetSystemTimePrecise)(void);
static BYTE *fault_pages;

static LONG CALLBACK fault_handler(EXCEPTION_POINTERS *ptrs)
{
    ULONG_PTR addr = ptrs->ExceptionRecord->ExceptionInformation[1];
    DWORD old;

    if (ptrs->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    if (addr - (ULONG_PTR)fault_pages >= FAULT_THREADS * 0x10000) return EXCEPTION_CONTINUE_SEARCH;
    VirtualProtect((void *)addr, 1, PAGE_READWRITE, &old);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI fault_thread(void *arg)
{
    DWORD old;

    set_started();
    while (!stop_counting)
    {
        VirtualProtect(arg, 1, PAGE_NOACCESS, &old);
        ++*(volatile LONG *)arg;
    }
    return 0;
}

static DWORD WINAPI clock_thread(void *arg)
{
    for (;;)
    {
        pRtlGetSystemTimePrecise();
        started = 1;
    }
    return 0;
}

static DWORD WINAPI suspend_thread(void *arg)
{
    CONTEXT context = { .ContextFlags = CONTEXT_FULL };
    BOOL ret;

    if (SuspendThread(arg) == ~0u) return 0;
    ret = GetThreadContext(arg, &context);
    ResumeThread(arg);
    return ret;
}

static int run_unix_call(void)
{
    HANDLE threads[FAULT_THREADS + 1], thread;
    unsigned int i, round, spin;
    void *handler;
    DWORD ret;

    pRtlGetSystemTimePrecise = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlGetSystemTimePrecise");
    fault_pages = VirtualAlloc(NULL, FAULT_THREADS * 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!pRtlGetSystemTimePrecise || !fault_pages)
    {
        printf("wine-build smoke test: %s unix-call failed: setup error %lu\n", ARCH, GetLastError());
        return 0;
    }
    handler = AddVectoredExceptionHandler(1, fault_handler);
    stop_counting = 0;
    for (i = 0; i < FAULT_THREADS; i++)
        if (!(threads[i] = start_thread(fault_thread, fault_pages + i * 0x10000))) return 0;
    if (!(threads[FAULT_THREADS] = start_thread(count_thread, NULL))) return 0;

    for (round = 0; round < UNIX_CALL_ROUNDS; round++)
    {
        if (!(thread = start_thread(clock_thread, NULL))) return 0;
        for (spin = next_random() % 20000; spin; spin--) YieldProcessor();
        terminate_thread(thread);

        if (!(thread = CreateThread(NULL, 0, suspend_thread, threads[FAULT_THREADS], 0, NULL))) return 0;
        if (WaitForSingleObject(thread, 5000) || !GetExitCodeThread(thread, &ret) || !ret)
        {
            printf("wine-build smoke test: %s unix-call failed: round %u: another thread can't be suspended\n",
                   ARCH, round);
            break;
        }
        CloseHandle(thread);
        if ((ret = WaitForMultipleObjects(FAULT_THREADS + 1, threads, FALSE, 0)) != WAIT_TIMEOUT)
        {
            printf("wine-build smoke test: %s unix-call failed: round %u: thread %lu, which nothing terminated, "
                   "has ended\n", ARCH, round, ret);
            break;
        }
    }
    /* the threads may not take the signal that ends them either */
    if (round < UNIX_CALL_ROUNDS)
    {
        fflush(stdout);
        TerminateProcess(GetCurrentProcess(), 1);
    }
    stop_counting = 1;
    WaitForMultipleObjects(FAULT_THREADS + 1, threads, TRUE, INFINITE);
    for (i = 0; i <= FAULT_THREADS; i++) CloseHandle(threads[i]);
    RemoveVectoredExceptionHandler(handler);
    VirtualFree(fault_pages, 0, MEM_RELEASE);
    return 1;
}

/* the cases about the memory of terminated threads */
static const struct
{
    const char *name;
    int (*run)(void);
    int by_default;
} memory_cases[] =
{
    { "memory", run_memory, 1 },
    { "many", run_many, MANY_BY_DEFAULT },
    { "queued", run_queued, 1 },
    { "once", run_once, 1 },
    { "overlapped", run_overlapped, 1 },
    { "fiber", run_fiber, 1 },
    { "random", run_random, 1 },
    { "other-process", run_other_process, 1 },
    { "message", run_message, 1 },
    { "callback", run_callback, 1 },
    { "crash", run_crash, CRASH_BY_DEFAULT },
    { "unix-call", run_unix_call, 1 },
};

/* Leaves a thread suspended in an alertable wait on waited_event, see
 * left_behind(). */
static int start_suspended_waiter(void)
{
    CONTEXT context;

    if (!(waited_event = CreateEventA(NULL, FALSE, FALSE, NULL))) return 0;
    ResetEvent(waited_event);
    if (!(waited_thread = start_thread(alertable_thread, waited_event))) return 0;
    Sleep(50);
    SuspendThread(waited_thread);
    /* returns once the thread is suspended */
    context.ContextFlags = CONTEXT_CONTROL;
    return GetThreadContext(waited_thread, &context);
}

static void end_suspended_waiter(void)
{
    terminate_thread(waited_thread);
    CloseHandle(waited_event);
}

static const struct
{
    const char *name;
    LPTHREAD_START_ROUTINE proc;
    int by_default;
    int check_wait;  /* auto-reset event; checked with left_behind() after the kill */
    int (*prepare)(void);
    int rounds;  /* 0 for the default */
    int check_cached;  /* the event of each round is cached; checked with reset_uncached() */
} cases[] =
{
    { "pulse", pulse_thread, 1, 0, .check_cached = 1 },
    { "wait", wait_thread, 1, 0 },
    { "wait-two", wait_two_thread, 1, 0 },
    { "close", close_thread, 1, 0 },
    { "alertable", alertable_thread, 1, 1, start_suspended_waiter },
    { "two-auto", two_auto_thread, 1, 1, start_suspended_waiter },
    { "new-page", new_page_thread, 1, 0, create_fillers, NEW_PAGES },
    { "query", query_thread, 1, 0, map_reserve_view },
    { "create", create_thread, 0, 0 },
};

static DWORD WINAPI single_wait_thread(void *arg)
{
    InterlockedExchange(&started, 1);
    WaitForSingleObject(arg, INFINITE);
    return 0;
}

/* whether a thread suspended in its wait on the auto-reset event misses a pulse */
static int pulse_missed(HANDLE event)
{
    CONTEXT context;
    HANDLE thread;
    DWORD ret;

    /* a waiter of an earlier try may have taken the pulse, and the set
     * that ended it then stayed */
    ResetEvent(event);
    started = 0;
    if (!(thread = CreateThread(NULL, 0, single_wait_thread, event, 0, NULL))) return 0;
    while (!started) YieldProcessor();
    Sleep(1);
    SuspendThread(thread);
    /* returns once the thread is suspended */
    context.ContextFlags = CONTEXT_CONTROL;
    GetThreadContext(thread, &context);
    PulseEvent(event);
    ResumeThread(thread);
    ret = WaitForSingleObject(thread, 20);
    SetEvent(event);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return ret == WAIT_TIMEOUT;
}

/* the nanoseconds per pair of a sample of SetEvent() and ResetEvent() */
static double set_reset_ns(HANDLE event)
{
    LARGE_INTEGER freq, start, end;
    int n;

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    for (n = 0; n < COST_CALLS; n++)
    {
        SetEvent(event);
        ResetEvent(event);
    }
    QueryPerformanceCounter(&end);
    return (end.QuadPart - start.QuadPart) * 1e9 / freq.QuadPart / COST_CALLS;
}

/* the nanoseconds a set and a reset take, medians of all samples */
struct wait_cost
{
    double event;     /* on the event of the round */
    double unused;    /* on unused_event */
    double waited;    /* on waited_event */
    int like_waited;  /* the samples in which event was closer to waited than to unused */
};

static int compare_doubles(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;

    return (x > y) - (x < y);
}

static struct wait_cost measure_wait_cost(HANDLE event)
{
    /* every order once, and each event equally often after each of the others,
     * also from one turn to the next */
    static const unsigned char orders[6][3] =
        { { 0, 1, 2 }, { 1, 0, 2 }, { 0, 2, 1 }, { 2, 1, 0 }, { 1, 2, 0 }, { 2, 0, 1 } };
    HANDLE events[3] = { event, unused_event, waited_event };
    double ns[3][COST_SAMPLES];
    struct wait_cost cost = { 0 };
    int i, k, n;

    for (i = 0; i < COST_SAMPLES; i++)
    {
        for (k = 0; k < 3; k++)
        {
            n = orders[i % 6][k];
            ns[n][i] = set_reset_ns(events[n]);
        }
        cost.like_waited += 2 * ns[0][i] > ns[1][i] + ns[2][i];
    }
    for (n = 0; n < 3; n++) qsort(ns[n], COST_SAMPLES, sizeof(ns[n][0]), compare_doubles);
    cost.event = ns[0][COST_SAMPLES / 2];
    cost.unused = ns[1][COST_SAMPLES / 2];
    cost.waited = ns[2][COST_SAMPLES / 2];
    return cost;
}

/* what a thread that was terminated in its wait on the auto-reset event left
 * behind, or NULL */
static const char *left_behind(HANDLE event, struct wait_cost *cost)
{
    static char slow[160];

    ResetEvent(event);
    SetEvent(event);
    SetEvent(event);
    if (WaitForSingleObject(event, 0)) return "two sets released no wait";
    if (!WaitForSingleObject(event, 0)) return "two sets released two later waits";
    *cost = measure_wait_cost(event);
    if (cost->like_waited > COST_SAMPLES * 2 / 3)
    {
        snprintf(slow, sizeof(slow), "a set and a reset take %.0f ns, %.0f on an unused event, %.0f on one with a "
                 "waiter; %d of %d samples are closer to the last", cost->event, cost->unused, cost->waited,
                 cost->like_waited, COST_SAMPLES);
        return slow;
    }
    if (!pulse_missed(event)) return "a suspended waiter got a pulse";
    return NULL;
}

/* the fastest of a few batches of ResetEvent() calls on the event, in
 * performance counter ticks */
static LONGLONG reset_ticks(HANDLE event)
{
    LARGE_INTEGER start, end;
    LONGLONG best = -1;
    int batch, n;

    for (batch = 0; batch < 3; batch++)
    {
        QueryPerformanceCounter(&start);
        for (n = 0; n < RESET_CALLS; n++) ResetEvent(event);
        QueryPerformanceCounter(&end);
        if (best < 0 || end.QuadPart - start.QuadPart < best) best = end.QuadPart - start.QuadPart;
    }
    return best;
}

/* whether calls on the event, whose handle has the value of the one of the
 * round before, ask the wineserver: over 12 times as slow as on the event
 * that stays open, and over 3 us per call */
struct reset_stats
{
    double min_ratio, max_ratio;  /* of the reused handle value against the open event */
    double min_us, max_us;        /* per call on the reused handle value */
};

static int reset_uncached(HANDLE event, struct reset_stats *stats)
{
    LARGE_INTEGER freq;
    LONGLONG ticks = reset_ticks(event), ref = reset_ticks(other_event);
    double ratio, us;

    QueryPerformanceFrequency(&freq);
    ratio = (double)ticks / (ref ? ref : 1);
    us = ticks * 1e6 / freq.QuadPart / RESET_CALLS;
    if (!stats->max_us || ratio < stats->min_ratio) stats->min_ratio = ratio;
    if (!stats->max_us || us < stats->min_us) stats->min_us = us;
    if (ratio > stats->max_ratio) stats->max_ratio = ratio;
    if (us > stats->max_us) stats->max_us = us;
    /* Natively a batch of cached calls lasts about 10 ticks of the counter,
     * so the ratio of a cached round reaches 13 at times: there only the
     * 3 us floor tells it from an uncached one (0.2 us against 9 us and
     * more, 0.8 us on a machine 4 times as slow). */
    return ticks > 12 * ref && ticks * 1000000 > 3 * RESET_CALLS * freq.QuadPart;
}

static int run_case(const char *name, LPTHREAD_START_ROUTINE proc, int check_wait,
                    int (*prepare)(void), int rounds, int check_cached)
{
    HANDLE event, thread;
    volatile unsigned int spin;
    struct reset_stats stats = { 0 };
    const char *left = NULL;
    struct wait_cost cost = { 0 }, worst = { 0 };
    int i, tries, uncached = 0;

    printf("wine-build smoke test: %s case %s\n", ARCH, name);
    fflush(stdout);

    if (prepare && !prepare())
    {
        printf("wine-build smoke test: %s %s failed: setup error %lu\n", ARCH, name, GetLastError());
        return 0;
    }
    if (!rounds) rounds = check_wait ? WAIT_ROUNDS : ROUNDS;
    for (i = 0; i < rounds; i++)
    {
        if (!(event = CreateEventA(NULL, !check_wait, FALSE, NULL)))
        {
            printf("wine-build smoke test: %s %s failed: CreateEvent error %lu\n", ARCH, name, GetLastError());
            return 0;
        }
        ResetEvent(event);
        if (check_cached && i) uncached += reset_uncached(event, &stats);

        started = 0;
        if (!(thread = CreateThread(NULL, 0, proc, event, 0, NULL)))
        {
            printf("wine-build smoke test: %s %s failed: CreateThread error %lu\n", ARCH, name, GetLastError());
            return 0;
        }
        while (!started) YieldProcessor();
        /* a kill while the wait registers can still leave it behind */
        if (check_wait) Sleep(SETTLE_TIME);
        else for (spin = next_random() % 20000; spin; spin--) YieldProcessor();

        TerminateThread(thread, 0);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        for (tries = 0; check_wait && tries < WAIT_TRIES && (left = left_behind(event, &cost)); tries++)
            Sleep(WAIT_PAUSE);
        if (left)
        {
            printf("wine-build smoke test: %s %s failed: round %d: %s\n", ARCH, name, i, left);
            return 0;
        }
        CloseHandle(event);
        /* of the try that passed */
        if (!i || cost.like_waited > worst.like_waited) worst = cost;
    }
    if (check_wait)
    {
        end_suspended_waiter();
        printf("wine-build smoke test: %s %s: a set and a reset take %.0f ns, %.0f on an unused event, %.0f on one "
               "with a waiter; at most %d of %d samples are closer to the last\n", ARCH, name, worst.event,
               worst.unused, worst.waited, worst.like_waited, COST_SAMPLES);
    }
    if (check_cached)
        printf("wine-build smoke test: %s %s: %d of %d rounds uncached; reused handle value "
               "%.2f to %.2f us per call, %.1f to %.1f times the open event\n", ARCH, name, uncached, rounds - 1,
               stats.min_us, stats.max_us, stats.min_ratio, stats.max_ratio);
    if (uncached > rounds / 4)
    {
        printf("wine-build smoke test: %s %s failed: calls on a reused handle value asked the wineserver in %d of %d rounds\n",
               ARCH, name, uncached, rounds - 1);
        return 0;
    }
    return 1;
}

/* whether to run a case: one named on the command line, or without names
 * one of the default */
static int is_selected(const char *name, int by_default, int argc, char **argv)
{
    int arg;

    for (arg = 1; arg < argc; arg++) if (!strcmp(argv[arg], name)) return 1;
    return argc == 1 && by_default;
}

int main(int argc, char **argv)
{
    unsigned int i;
    int ran = 0;

    if (argc > 1 && !strcmp(argv[1], "--terminate")) return terminate_inherited(argc, argv);

    other_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    other_auto_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    unused_event = CreateEventA(NULL, FALSE, FALSE, NULL);
    /* map their msync pages now; only new-page has its thread map pages */
    ResetEvent(other_event);
    ResetEvent(other_auto_event);
    ResetEvent(unused_event);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        if (!is_selected(cases[i].name, cases[i].by_default, argc, argv)) continue;
        if (!run_case(cases[i].name, cases[i].proc, cases[i].check_wait, cases[i].prepare, cases[i].rounds,
                      cases[i].check_cached))
            return 1;
        ran++;
    }
    for (i = 0; i < sizeof(memory_cases) / sizeof(memory_cases[0]); i++)
    {
        if (!is_selected(memory_cases[i].name, memory_cases[i].by_default, argc, argv)) continue;
        printf("wine-build smoke test: %s case %s\n", ARCH, memory_cases[i].name);
        fflush(stdout);
        if (!memory_cases[i].run()) return 1;
        ran++;
    }
    if (!ran)
    {
        printf("wine-build smoke test: %s no such case\n", ARCH);
        return 1;
    }
    printf("wine-build smoke test: %s TerminateThread cases passed\n", ARCH);
    return 0;
}
