// What Windows' thread pool does when an object, its cleanup group, its pool or
// its callback library goes away before its callbacks ran:
//
// - I/O operations that outlast their object, group or pool
// - I/O operations that fail to start
// - work, simple callbacks, timers and waits on a closed pool
// - which objects get the cancel callback of their group
// - callbacks that one thread cancels while another one waits for them
// - the callback library of each kind of object, and what the thread that holds
//   the loader lock can do while a callback with a library is due
//
//   threadpool.exe
//
// Each case runs in a process of its own, as some may hang or crash, and
// prints what happens in the order it happens. "A" and "B" are I/O objects.
// Their operations are one-byte reads from pipes, numbered in the order they
// were started. Only the cases about the callback library set one: Windows
// unloads it under an open object, and then does not run the callback.
//
// The control is an operation whose callback is waited for.
#include "measure.hpp"
#include <atomic>
#include <iterator>
#include <thread>

static const char library_name[] = "cabinet.dll";
static constexpr DWORD case_timeout = 10000;

static HMODULE library;
static DWORD main_thread, private_thread;
static SRWLOCK output_lock = SRWLOCK_INIT;
static std::atomic<unsigned> callbacks;

static void event(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    AcquireSRWLockExclusive(&output_lock);
    printf("  ");
    vprintf(format, args);
    printf("\n");
    ReleaseSRWLockExclusive(&output_lock);
    va_end(args);
}

static const char *this_thread()
{
    const DWORD id = GetCurrentThreadId();
    if (id == main_thread) return "the main thread";
    if (id == private_thread) return "the private pool's thread";
    return "another thread";
}

// Prints a call before and after it, so a hang shows where it is.
template <typename Call> static void step(const char *name, Call call)
{
    event("%s", name);
    call();
    event("%s returns", name);
}

// Long enough for a callback or an unload that is due.
static void settle() { Sleep(500); }

struct Operation {
    OVERLAPPED overlapped;
    const char *name;
    char data;
};

// Static, as a late completion may still use them.
static Operation reads[] = {{{}, "read 1", 0}, {{}, "read 2", 0}, {{}, "read 3", 0}, {{}, "read 4", 0}};

static const char *name_of(const void *overlapped)
{
    for (const auto &read : reads)
        if (&read.overlapped == overlapped) return read.name;
    return "an unknown OVERLAPPED";
}

struct Object {
    const char *name;
    HANDLE server, client, began;
    PTP_IO io;
    DWORD busy;
    bool closes_itself;
};

static Object a = {"A"}, b = {"B"};

static void CALLBACK io_callback(PTP_CALLBACK_INSTANCE, void *context, void *overlapped, ULONG result, ULONG_PTR bytes,
                                 PTP_IO io)
{
    Object *object = static_cast<Object *>(context);
    event("callback of %s begins: %s, error %lu, %u bytes, on %s", object->name, name_of(overlapped), result,
          static_cast<unsigned>(bytes), this_thread());
    SetEvent(object->began);
    Sleep(object->busy);
    if (object->closes_itself) step("CloseThreadpoolIo(A) in the callback", [&] { CloseThreadpoolIo(io); });
    event("callback of %s ends", object->name);
    callbacks++;
}

static void CALLBACK thread_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WORK)
{
    private_thread = GetCurrentThreadId();
}

static void CALLBACK busy_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WORK) { settle(); }

static void CALLBACK long_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WORK) { Sleep(4000); }

static void CALLBACK work_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WORK)
{
    event("work callback, on %s", this_thread());
}

static void CALLBACK slow_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WORK)
{
    event("work callback begins, on %s", this_thread());
    settle();
    event("work callback ends");
}

static void CALLBACK simple_callback(PTP_CALLBACK_INSTANCE, void *)
{
    event("simple callback, on %s", this_thread());
}

static void CALLBACK timer_callback(PTP_CALLBACK_INSTANCE, void *, PTP_TIMER)
{
    event("timer callback, on %s", this_thread());
}

static void CALLBACK wait_callback(PTP_CALLBACK_INSTANCE, void *, PTP_WAIT, TP_WAIT_RESULT result)
{
    event("wait callback, result %lu, on %s", result, this_thread());
}

static void CALLBACK group_cancel_callback(void *context, void *)
{
    event("cancel callback of the group for %s", static_cast<Object *>(context)->name);
}

static void create(Object &object, PTP_CALLBACK_ENVIRON environment)
{
    char name[64];
    snprintf(name, sizeof(name), "\\\\.\\pipe\\measure_threadpool_%lu_%s", GetCurrentProcessId(), object.name);
    object.server = CreateNamedPipeA(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, 0, 1, 64, 64, 0, nullptr);
    object.client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    object.began = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (object.server == INVALID_HANDLE_VALUE || object.client == INVALID_HANDLE_VALUE) stop("no pipe");
    object.io = CreateThreadpoolIo(object.server, io_callback, &object, environment);
    if (!object.io) stop("CreateThreadpoolIo failed, %lu", GetLastError());
}

static void start(Object &object, Operation &read)
{
    StartThreadpoolIo(object.io);
    if (ReadFile(object.server, &read.data, 1, nullptr, &read.overlapped) || GetLastError() != ERROR_IO_PENDING)
        stop("%s is not pending, %lu", read.name, GetLastError());
    event("%s of %s is pending", read.name, object.name);
}

// Ends the oldest pending read of the object.
static void complete(Object &object, const Operation &read)
{
    DWORD size;
    event("%s of %s completes", read.name, object.name);
    if (!WriteFile(object.client, "", 1, &size, nullptr)) stop("WriteFile failed, %lu", GetLastError());
}

static void show_library()
{
    event("%s is %s", library_name, GetModuleHandleA(library_name) ? "loaded" : "not loaded");
}

// Leaves the references of the pool as the only ones.
static void free_library()
{
    event("FreeLibrary()");
    FreeLibrary(library);
    show_library();
}

struct DllNotification {
    ULONG flags;
    const void *full_name, *base_name;
    void *base;
    ULONG size;
};

static void CALLBACK dll_notification(ULONG reason, const DllNotification *data, void *)
{
    if (reason == 2 && data->base == library) event("%s is unloaded, on %s", library_name, this_thread());
}

struct Environment {
    TP_CALLBACK_ENVIRON env;
    PTP_CLEANUP_GROUP group = nullptr;
    PTP_POOL pool = nullptr;

    Environment()
    {
        InitializeThreadpoolEnvironment(&env);
    }

    void add_library() { SetThreadpoolCallbackLibrary(&env, library); }

    void add_group()
    {
        group = CreateThreadpoolCleanupGroup();
        if (!group) stop("no cleanup group, %lu", GetLastError());
        SetThreadpoolCallbackCleanupGroup(&env, group, group_cancel_callback);
    }

    // A pool with one thread, which it keeps.
    void add_pool()
    {
        TP_CALLBACK_ENVIRON plain;
        pool = CreateThreadpool(nullptr);
        if (!pool) stop("no pool, %lu", GetLastError());
        SetThreadpoolThreadMaximum(pool, 1);
        if (!SetThreadpoolThreadMinimum(pool, 1)) stop("the pool has no thread, %lu", GetLastError());
        SetThreadpoolCallbackPool(&env, pool);
        InitializeThreadpoolEnvironment(&plain);
        SetThreadpoolCallbackPool(&plain, pool);
        const PTP_WORK work = CreateThreadpoolWork(thread_callback, nullptr, &plain);
        SubmitThreadpoolWork(work);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        CloseThreadpoolWork(work);
    }

    void close_group(bool cancel)
    {
        step(cancel ? "CloseThreadpoolCleanupGroupMembers(cancel)" : "CloseThreadpoolCleanupGroupMembers()",
             [&] { CloseThreadpoolCleanupGroupMembers(group, cancel, nullptr); });
        CloseThreadpoolCleanupGroup(group);
    }

    void close_pool()
    {
        step("CloseThreadpool()", [&] { CloseThreadpool(pool); });
    }
};

static void close_object(Object &object)
{
    event("CloseThreadpoolIo(%s)", object.name);
    CloseThreadpoolIo(object.io);
    event("CloseThreadpoolIo(%s) returns", object.name);
}

static void cancel_callbacks()
{
    step("WaitForThreadpoolIoCallbacks(A, cancel)", [] { WaitForThreadpoolIoCallbacks(a.io, TRUE); });
}

static void wait_callbacks()
{
    step("WaitForThreadpoolIoCallbacks(A)", [] { WaitForThreadpoolIoCallbacks(a.io, FALSE); });
}

static void end()
{
    settle();
    event("the process lives");
}

static void control()
{
    Environment e;
    create(a, &e.env);
    start(a, reads[0]);
    complete(a, reads[0]);
    WaitForThreadpoolIoCallbacks(a.io, FALSE);
    if (callbacks != 1) {
        event("CONTROL FAILED: %u callbacks", callbacks.load());
        exit(CONTROL_FAILED);
    }
    close_object(a);
    end();
}

static void library_idle()
{
    Environment e;
    e.add_library();
    create(a, &e.env);
    free_library();
    close_object(a);
    end();
}

static void library_idle_work()
{
    Environment e;
    e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    free_library();
    step("CloseThreadpoolWork()", [&] { CloseThreadpoolWork(work); });
    end();
}

static void library_pending()
{
    Environment e;
    e.add_library();
    create(a, &e.env);
    start(a, reads[0]);
    free_library();
    complete(a, reads[0]);
    settle();
    close_object(a);
    end();
}

static void library_queued()
{
    Environment e;
    e.add_pool();
    const PTP_WORK busy = CreateThreadpoolWork(busy_callback, nullptr, &e.env);
    e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    SubmitThreadpoolWork(busy);
    Sleep(100);
    event("SubmitThreadpoolWork()");
    SubmitThreadpoolWork(work);
    free_library();
    settle();
    settle();
    show_library();
    end();
}

static void library_queued_simple()
{
    Environment e;
    e.add_pool();
    const PTP_WORK busy = CreateThreadpoolWork(busy_callback, nullptr, &e.env);
    e.add_library();
    SubmitThreadpoolWork(busy);
    Sleep(100);
    event("TrySubmitThreadpoolCallback()");
    if (!TrySubmitThreadpoolCallback(simple_callback, nullptr, &e.env)) stop("no callback, %lu", GetLastError());
    free_library();
    settle();
    settle();
    show_library();
    end();
}

static void wait_work(PTP_WORK work, bool cancel)
{
    step(cancel ? "WaitForThreadpoolWorkCallbacks(cancel)" : "WaitForThreadpoolWorkCallbacks()",
         [&] { WaitForThreadpoolWorkCallbacks(work, cancel); });
}

// A callback is due after its library was freed, and is waited for.
static void library_gone_wait()
{
    Environment e;
    e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    free_library();
    step("SubmitThreadpoolWork()", [&] { SubmitThreadpoolWork(work); });
    wait_work(work, false);
    end();
}

static void library_gone_simple()
{
    Environment e;
    e.add_library();
    free_library();
    const BOOL ret = TrySubmitThreadpoolCallback(simple_callback, nullptr, &e.env);
    event("TrySubmitThreadpoolCallback(): %d, error %lu", ret, ret ? 0 : GetLastError());
    end();
}

// Held by the main thread, as in a DllMain. No thread can start or end meanwhile.
class LoaderLock {
    ULONG_PTR cookie;

    template <typename Function> static Function get(const char *name)
    {
        const auto function = GetProcAddress(GetModuleHandleA("ntdll.dll"), name);
        if (!function) stop("no %s", name);
        return reinterpret_cast<Function>(reinterpret_cast<void *>(function));
    }

public:
    LoaderLock()
    {
        const auto lock = get<LONG(WINAPI *)(ULONG, ULONG *, ULONG_PTR *)>("LdrLockLoaderLock");
        if (lock(0, nullptr, &cookie)) stop("no loader lock");
        event("the loader lock is taken");
    }

    void release()
    {
        event("the loader lock is released");
        get<LONG(WINAPI *)(ULONG, ULONG_PTR)>("LdrUnlockLoaderLock")(0, cookie);
    }
};

// A thread that makes a call when it is told to. It may hang. The main thread
// prints that the call returned, so the order of the lines is always the same.
class OtherThread {
    const HANDLE told = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    const HANDLE returned = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    const char *const name;

public:
    template <typename Call> OtherThread(const char *name, Call call) : name(name)
    {
        std::thread([told = told, returned = returned, name, call] {
            WaitForSingleObject(told, INFINITE);
            event("%s in another thread", name);
            call();
            SetEvent(returned);
        }).detach();
        settle();
    }

    void go()
    {
        SetEvent(told);
        show_return();
    }

    void show_return()
    {
        settle();
        if (WaitForSingleObject(returned, 0) == WAIT_OBJECT_0) event("%s in another thread returns", name);
    }
};

enum class Holder { only_holds, cancels, waits, waits_for_running };

// Whether a callback can begin and end while the main thread holds the loader
// lock, and whether that thread can wait for it.
static void library_loader_lock(bool with_library, Holder holder)
{
    const bool running = holder == Holder::waits_for_running;
    Environment e;
    e.add_pool();
    if (with_library) e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(running ? slow_callback : work_callback, nullptr, &e.env);
    if (running) {
        SubmitThreadpoolWork(work);
        Sleep(100);
    }
    LoaderLock lock;
    if (!running) {
        SubmitThreadpoolWork(work);
        settle();
    }
    if (holder != Holder::only_holds) wait_work(work, holder == Holder::cancels);
    lock.release();
    settle();
    end();
}

enum class Kind { wait, timed_out_wait, timer };

// A wait or a timer with a callback library, in the private pool. The wait
// ends when its event is set, the others are due one second after set().
class Later {
    const Kind kind;
    const DWORD busy;
    const HANDLE handle = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    const HANDLE began = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    PTP_WAIT wait = nullptr;
    PTP_TIMER timer = nullptr;

    void run(const char *name)
    {
        event("%s callback begins, on %s", name, this_thread());
        SetEvent(began);
        Sleep(busy);
        event("%s callback ends", name);
    }

    static void CALLBACK wait_ends(PTP_CALLBACK_INSTANCE, void *context, PTP_WAIT, TP_WAIT_RESULT result)
    {
        static_cast<Later *>(context)->run(result == WAIT_OBJECT_0 ? "wait" : "timed out wait");
    }

    static void CALLBACK timer_is_due(PTP_CALLBACK_INSTANCE, void *context, PTP_TIMER)
    {
        static_cast<Later *>(context)->run("timer");
    }

public:
    Later(Kind kind, PTP_CALLBACK_ENVIRON environment, DWORD busy = 0) : kind(kind), busy(busy)
    {
        if (kind == Kind::timer)
            timer = CreateThreadpoolTimer(timer_is_due, this, environment);
        else
            wait = CreateThreadpoolWait(wait_ends, this, environment);
        if (!timer && !wait) stop("no object, %lu", GetLastError());
    }

    void set()
    {
        const ULONGLONG relative = -1000 * 10000ll;
        FILETIME due;
        due.dwLowDateTime = static_cast<DWORD>(relative);
        due.dwHighDateTime = static_cast<DWORD>(relative >> 32);
        event("the %s is set", timer ? "timer" : "wait");
        if (timer)
            SetThreadpoolTimer(timer, &due, 0, 0);
        else
            SetThreadpoolWait(wait, handle, kind == Kind::timed_out_wait ? &due : nullptr);
    }

    // Returns when the callback has had the time to begin.
    void fall_due()
    {
        if (kind == Kind::wait) {
            event("SetEvent()");
            SetEvent(handle);
        } else
            Sleep(1000);
        settle();
    }

    void until_begun() { WaitForSingleObject(began, INFINITE); }

    void wait_callbacks()
    {
        if (timer)
            step("WaitForThreadpoolTimerCallbacks()", [&] { WaitForThreadpoolTimerCallbacks(timer, FALSE); });
        else
            step("WaitForThreadpoolWaitCallbacks()", [&] { WaitForThreadpoolWaitCallbacks(wait, FALSE); });
    }

    void close()
    {
        if (timer)
            step("CloseThreadpoolTimer()", [&] { CloseThreadpoolTimer(timer); });
        else
            step("CloseThreadpoolWait()", [&] { CloseThreadpoolWait(wait); });
        show_library();
    }
};

static void later_loader_lock(Kind kind, bool waits)
{
    Environment e;
    e.add_pool();
    e.add_library();
    Later later(kind, &e.env);
    later.set();
    settle();
    LoaderLock lock;
    later.fall_due();
    if (waits) later.wait_callbacks();
    lock.release();
    settle();
    end();
}

static void later_freed(Kind kind)
{
    Environment e;
    e.add_pool();
    e.add_library();
    Later later(kind, &e.env);
    later.set();
    settle();
    free_library();
    later.fall_due();
    show_library();
    later.close();
    end();
}

static void later_gone(Kind kind)
{
    Environment e;
    e.add_pool();
    e.add_library();
    Later later(kind, &e.env);
    free_library();
    later.set();
    settle();
    later.fall_due();
    later.wait_callbacks();
    later.close();
    end();
}

static void later_running(Kind kind)
{
    Environment e;
    e.add_pool();
    e.add_library();
    Later later(kind, &e.env, 1000);
    later.set();
    later.fall_due();
    later.until_begun();
    free_library();
    settle();
    settle();
    show_library();
    later.close();
    end();
}

static void library_loader_lock_io()
{
    Environment e;
    e.add_pool();
    e.add_library();
    create(a, &e.env);
    start(a, reads[0]);
    settle();
    LoaderLock lock;
    complete(a, reads[0]);
    settle();
    lock.release();
    settle();
    end();
}

// The default pool has a due callback that needs the loader lock.
static void library_loader_lock_create()
{
    Environment e;
    const HANDLE handle = CreateEventA(nullptr, TRUE, TRUE, nullptr);
    const PTP_WORK first = CreateThreadpoolWork(work_callback, nullptr, nullptr);
    SubmitThreadpoolWork(first);
    WaitForThreadpoolWorkCallbacks(first, FALSE);
    e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    LoaderLock lock;
    SubmitThreadpoolWork(work);
    settle();
    step("CreateThreadpoolWait(), SetThreadpoolWait()",
         [&] { SetThreadpoolWait(CreateThreadpoolWait(wait_callback, nullptr, nullptr), handle, nullptr); });
    step("CreateThreadpoolIo(A)", [] { create(a, nullptr); });
    close_object(a);
    settle();
    lock.release();
    settle();
    end();
}

static void library_loader_lock_group()
{
    static Object simple = {"the simple callback"};
    Environment e;
    e.add_pool();
    e.add_library();
    e.add_group();
    LoaderLock lock;
    if (!TrySubmitThreadpoolCallback(simple_callback, &simple, &e.env)) stop("no callback, %lu", GetLastError());
    settle();
    e.close_group(true);
    lock.release();
    settle();
    end();
}

// The other thread waits for the callback that the main thread cancels.
static void other_waits_loader_lock()
{
    Environment e;
    e.add_pool();
    e.add_library();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    OtherThread other("WaitForThreadpoolWorkCallbacks()", [work] { WaitForThreadpoolWorkCallbacks(work, FALSE); });
    LoaderLock lock;
    SubmitThreadpoolWork(work);
    settle();
    other.go();
    wait_work(work, true);
    other.show_return();
    lock.release();
    settle();
    end();
}

static void other_waits_queued()
{
    Environment e;
    e.add_pool();
    const PTP_WORK busy = CreateThreadpoolWork(long_callback, nullptr, &e.env);
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    OtherThread other("WaitForThreadpoolWorkCallbacks()", [work] { WaitForThreadpoolWorkCallbacks(work, FALSE); });
    SubmitThreadpoolWork(busy);
    Sleep(100);
    SubmitThreadpoolWork(work);
    other.go();
    wait_work(work, true);
    other.show_return();
    end();
}

static void other_waits_io()
{
    Environment e;
    create(a, &e.env);
    start(a, reads[0]);
    OtherThread other("WaitForThreadpoolIoCallbacks(A)", [] { WaitForThreadpoolIoCallbacks(a.io, FALSE); });
    other.go();
    cancel_callbacks();
    other.show_return();
    end();
}

static void library_running()
{
    Environment e;
    e.add_library();
    a.busy = 500;
    create(a, &e.env);
    start(a, reads[0]);
    complete(a, reads[0]);
    WaitForSingleObject(a.began, INFINITE);
    free_library();
    settle();
    settle();
    show_library();
    close_object(a);
    end();
}

static void closed_pending(unsigned count)
{
    Environment e;
    create(a, &e.env);
    for (unsigned i = 0; i < count; i++) start(a, reads[i]);
    close_object(a);
    settle();
    for (unsigned i = 0; i < count; i++) {
        complete(a, reads[i]);
        settle();
    }
    end();
}

static void closed_cancelled(bool completed)
{
    Environment e;
    create(a, &e.env);
    start(a, reads[0]);
    cancel_callbacks();
    if (completed) complete(a, reads[0]);
    settle();
    close_object(a);
    settle();
    if (!completed) complete(a, reads[0]);
    end();
}

static void closed_one_cancelled()
{
    Environment e;
    create(a, &e.env);
    start(a, reads[0]);
    cancel_callbacks();
    start(a, reads[1]);
    close_object(a);
    complete(a, reads[0]);
    settle();
    complete(a, reads[1]);
    end();
}

static void order()
{
    Environment e;
    e.add_pool();
    create(a, &e.env);
    for (unsigned i = 0; i < 3; i++) start(a, reads[i]);
    const PTP_WORK work = CreateThreadpoolWork(busy_callback, nullptr, &e.env);
    SubmitThreadpoolWork(work);
    Sleep(100);
    for (unsigned i = 0; i < 3; i++) complete(a, reads[i]);
    wait_callbacks();
    CloseThreadpoolWork(work);
    close_object(a);
    end();
}

// Which objects of a group get the cancel callback.
static void group_objects(bool submitted, bool cancel)
{
    static Object names[] = {{"the work object"}, {"the timer"}, {"the wait"}};
    Environment e;
    e.add_group();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, &names[0], &e.env);
    CreateThreadpoolTimer(timer_callback, &names[1], &e.env);
    CreateThreadpoolWait(wait_callback, &names[2], &e.env);
    create(a, &e.env);
    if (submitted) {
        SubmitThreadpoolWork(work);
        WaitForThreadpoolWorkCallbacks(work, FALSE);
        start(a, reads[0]);
        complete(a, reads[0]);
        wait_callbacks();
    }
    e.close_group(cancel);
    end();
}

static void group_open()
{
    Environment e;
    e.add_group();
    a.busy = 200;
    create(a, &e.env);
    start(a, reads[0]);
    std::thread other([] {
        settle();
        complete(a, reads[0]);
    });
    e.close_group(false);
    other.join();
    end();
}

static void group_open_cancel()
{
    Environment e;
    e.add_group();
    create(a, &e.env);
    start(a, reads[0]);
    e.close_group(true);
    settle();
    create(b, nullptr);
    start(b, reads[1]);
    complete(a, reads[0]);
    settle();
    complete(b, reads[1]);
    settle();
    close_object(b);
    end();
}

static void group_closing_callback()
{
    Environment e;
    e.add_group();
    a.busy = 500;
    a.closes_itself = true;
    create(a, &e.env);
    start(a, reads[0]);
    complete(a, reads[0]);
    WaitForSingleObject(a.began, INFINITE);
    e.close_group(false);
    end();
}

static void group_closed(bool cancel)
{
    Environment e;
    e.add_group();
    create(a, &e.env);
    create(b, nullptr);
    start(a, reads[0]);
    close_object(a);
    std::thread other([] {
        settle();
        settle();
        complete(a, reads[0]);
    });
    e.close_group(cancel);
    settle();
    other.join();
    settle();
    start(b, reads[1]);
    complete(b, reads[1]);
    settle();
    close_object(b);
    end();
}

static void group_busy_cancel()
{
    Environment e;
    e.add_group();
    e.add_pool();
    a.busy = 1000;
    create(a, &e.env);
    for (unsigned i = 0; i < 3; i++) start(a, reads[i]);
    complete(a, reads[0]);
    WaitForSingleObject(a.began, INFINITE);
    complete(a, reads[1]);
    Sleep(200);
    e.close_group(true);
    settle();
    complete(a, reads[2]);
    end();
}

static void failed_start(bool cancel)
{
    Environment e;
    create(a, &e.env);
    event("StartThreadpoolIo(A)");
    StartThreadpoolIo(a.io);
    if (cancel) cancel_callbacks();
    const BOOL ret = ReadFile(a.server, nullptr, 1, nullptr, &reads[0].overlapped);
    event("ReadFile() without a buffer: %d, error %lu", ret, ret ? 0 : GetLastError());
    step("CancelThreadpoolIo(A)", [] { CancelThreadpoolIo(a.io); });
    wait_callbacks();
    start(a, reads[1]);
    complete(a, reads[1]);
    wait_callbacks();
    close_object(a);
    end();
}

enum class Close { after_completion, before_pool, after_pool };

static void pool_closed(Close when)
{
    Environment e;
    e.add_pool();
    create(a, &e.env);
    start(a, reads[0]);
    if (when == Close::before_pool) close_object(a);
    e.close_pool();
    if (when == Close::after_pool) close_object(a);
    settle();
    complete(a, reads[0]);
    settle();
    if (when == Close::after_completion) {
        event("the process lives");
        close_object(a);
    }
    end();
}

static void pool_closed_next()
{
    Environment e;
    e.add_pool();
    create(a, &e.env);
    e.close_pool();
    settle();
    start(a, reads[0]);
    complete(a, reads[0]);
    settle();
    close_object(a);
    end();
}

// Work that waits behind the pool's busy thread when the pool is closed.
static void pool_closed_queued()
{
    Environment e;
    e.add_pool();
    const PTP_WORK busy = CreateThreadpoolWork(busy_callback, nullptr, &e.env);
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    SubmitThreadpoolWork(busy);
    Sleep(100);
    event("SubmitThreadpoolWork()");
    SubmitThreadpoolWork(work);
    e.close_pool();
    settle();
    end();
}

static void pool_closed_wait_work(bool cancel)
{
    Environment e;
    e.add_pool();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    e.close_pool();
    settle();
    step("SubmitThreadpoolWork()", [&] { SubmitThreadpoolWork(work); });
    wait_work(work, cancel);
    end();
}

static void pool_closed_wait_io(bool cancel)
{
    Environment e;
    e.add_pool();
    create(a, &e.env);
    start(a, reads[0]);
    e.close_pool();
    settle();
    complete(a, reads[0]);
    settle();
    if (cancel)
        cancel_callbacks();
    else
        wait_callbacks();
    end();
}

static void pool_closed_work()
{
    Environment e;
    e.add_pool();
    const PTP_WORK work = CreateThreadpoolWork(work_callback, nullptr, &e.env);
    e.close_pool();
    settle();
    step("SubmitThreadpoolWork()", [&] { SubmitThreadpoolWork(work); });
    settle();
    step("CloseThreadpoolWork()", [&] { CloseThreadpoolWork(work); });
    end();
}

// The work object keeps the pool.
static void pool_closed_simple()
{
    Environment e;
    e.add_pool();
    CreateThreadpoolWork(work_callback, nullptr, &e.env);
    e.close_pool();
    settle();
    const BOOL ret = TrySubmitThreadpoolCallback(simple_callback, nullptr, &e.env);
    event("TrySubmitThreadpoolCallback(): %d", ret);
    end();
}

static void pool_closed_timer(bool cancel)
{
    Environment e;
    FILETIME due;
    e.add_pool();
    const PTP_TIMER timer = CreateThreadpoolTimer(timer_callback, nullptr, &e.env);
    const ULONGLONG relative = -500 * 10000ll;
    due.dwLowDateTime = static_cast<DWORD>(relative);
    due.dwHighDateTime = static_cast<DWORD>(relative >> 32);
    event("the timer is set");
    SetThreadpoolTimer(timer, &due, 0, 0);
    e.close_pool();
    settle();
    settle();
    if (cancel)
        step("WaitForThreadpoolTimerCallbacks(cancel)", [&] { WaitForThreadpoolTimerCallbacks(timer, TRUE); });
    step("CloseThreadpoolTimer()", [&] { CloseThreadpoolTimer(timer); });
    end();
}

static void pool_closed_wait(bool cancel)
{
    Environment e;
    const HANDLE handle = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    e.add_pool();
    const PTP_WAIT wait = CreateThreadpoolWait(wait_callback, nullptr, &e.env);
    event("the wait is set");
    SetThreadpoolWait(wait, handle, nullptr);
    e.close_pool();
    settle();
    event("SetEvent()");
    SetEvent(handle);
    settle();
    if (cancel)
        step("WaitForThreadpoolWaitCallbacks(cancel)", [&] { WaitForThreadpoolWaitCallbacks(wait, TRUE); });
    step("CloseThreadpoolWait()", [&] { CloseThreadpoolWait(wait); });
    end();
}

static const struct {
    const char *title;
    void (*run)();
} cases[] = {
    {"control: an operation whose callback is waited for", control},
    {"library: freed while an I/O object is idle", library_idle},
    {"library: freed while a work object is idle", library_idle_work},
    {"library: freed while an operation is pending", library_pending},
    {"library: freed while a callback is queued", library_queued},
    {"library: freed while a simple callback is queued", library_queued_simple},
    {"library: freed before a callback is due and waited for", library_gone_wait},
    {"library: freed before a simple callback is submitted", library_gone_simple},
    {"library: freed while a callback runs", library_running},
    {"library: a callback with one is due while the loader lock is held",
     [] { library_loader_lock(true, Holder::only_holds); }},
    {"library: a callback without one is due while the loader lock is held",
     [] { library_loader_lock(false, Holder::only_holds); }},
    {"library: the holder of the loader lock cancels a due callback",
     [] { library_loader_lock(true, Holder::cancels); }},
    {"library: the holder of the loader lock waits for a due callback",
     [] { library_loader_lock(true, Holder::waits); }},
    {"library: the holder of the loader lock waits for a running callback",
     [] { library_loader_lock(true, Holder::waits_for_running); }},
    {"library: a wait ends while the loader lock is held", [] { later_loader_lock(Kind::wait, false); }},
    {"library: a wait times out while the loader lock is held",
     [] { later_loader_lock(Kind::timed_out_wait, false); }},
    {"library: a timer is due while the loader lock is held", [] { later_loader_lock(Kind::timer, false); }},
    {"library: the holder of the loader lock waits for the callback of a wait that ended",
     [] { later_loader_lock(Kind::wait, true); }},
    {"library: the holder of the loader lock waits for the callback of a wait that timed out",
     [] { later_loader_lock(Kind::timed_out_wait, true); }},
    {"library: the holder of the loader lock waits for the callback of a timer that is due",
     [] { later_loader_lock(Kind::timer, true); }},
    {"library: freed while a wait is set, then the wait ends", [] { later_freed(Kind::wait); }},
    {"library: freed while a wait is set, then the wait times out", [] { later_freed(Kind::timed_out_wait); }},
    {"library: freed while a timer is set, then the timer is due", [] { later_freed(Kind::timer); }},
    {"library: freed before a wait is set, then the wait ends", [] { later_gone(Kind::wait); }},
    {"library: freed before a timer is set, then the timer is due", [] { later_gone(Kind::timer); }},
    {"library: freed while the callback of a wait runs", [] { later_running(Kind::wait); }},
    {"library: freed while the callback of a timer runs", [] { later_running(Kind::timer); }},
    {"library: an operation completes while the loader lock is held", library_loader_lock_io},
    {"library: the holder of the loader lock creates other objects while a callback is due",
     library_loader_lock_create},
    {"library: the holder of the loader lock closes the group of a due simple callback with cancelling",
     library_loader_lock_group},
    {"library: the holder of the loader lock cancels a due callback that another thread waits for",
     other_waits_loader_lock},
    {"queued work is cancelled while another thread waits for it", other_waits_queued},
    {"an operation is pending, its callback is cancelled while another thread waits for it", other_waits_io},
    {"the object is closed with an operation pending", [] { closed_pending(1); }},
    {"the object is closed with two operations pending", [] { closed_pending(2); }},
    {"the callback is cancelled, the operation completes, the object is closed", [] { closed_cancelled(true); }},
    {"the callback is cancelled, the object is closed, the operation completes", [] { closed_cancelled(false); }},
    {"the first of two callbacks is cancelled, then the object is closed", closed_one_cancelled},
    {"three operations complete while the pool's only thread is busy", order},
    {"a group of idle objects is closed", [] { group_objects(false, false); }},
    {"a group of idle objects is closed with cancelling", [] { group_objects(false, true); }},
    {"a group is closed after the callbacks of its work and I/O objects ran, its timer and wait are idle",
     [] { group_objects(true, false); }},
    {"the group of an open object is closed with an operation pending", group_open},
    {"the same with cancelling, then another object", group_open_cancel},
    {"the callback closes its object while the group is being closed", group_closing_callback},
    {"the object is closed with an operation pending, then its group", [] { group_closed(false); }},
    {"the same with cancelling", [] { group_closed(true); }},
    {"the group is closed with cancelling: one callback runs, one is queued, one operation is pending",
     group_busy_cancel},
    {"an operation fails to start", [] { failed_start(false); }},
    {"an operation fails to start after its callback was cancelled", [] { failed_start(true); }},
    {"the pool is closed, the operation completes, the object is closed",
     [] { pool_closed(Close::after_completion); }},
    {"the object is closed, the pool is closed, the operation completes", [] { pool_closed(Close::before_pool); }},
    {"the pool is closed, the object is closed, the operation completes", [] { pool_closed(Close::after_pool); }},
    {"the pool is closed before the operation starts", pool_closed_next},
    {"the pool is closed while work is queued", pool_closed_queued},
    {"the pool is closed before work is submitted", pool_closed_work},
    {"the same, and the work is waited for", [] { pool_closed_wait_work(false); }},
    {"the same with cancelling", [] { pool_closed_wait_work(true); }},
    {"the pool is closed, the operation completes, its callback is waited for", [] { pool_closed_wait_io(false); }},
    {"the pool is closed, the operation completes, its callback is cancelled", [] { pool_closed_wait_io(true); }},
    {"the pool is closed before a simple callback is submitted", pool_closed_simple},
    {"the pool is closed before a timer is due", [] { pool_closed_timer(false); }},
    {"the pool is closed before a timer is due, its callback is cancelled", [] { pool_closed_timer(true); }},
    {"the pool is closed before a wait ends", [] { pool_closed_wait(false); }},
    {"the pool is closed before a wait ends, its callback is cancelled", [] { pool_closed_wait(true); }},
};

static int run_case(unsigned index)
{
    using Register = LONG(WINAPI *)(ULONG, decltype(&dll_notification), void *, void **);
    void *cookie;
    setvbuf(stdout, nullptr, _IONBF, 0);
    _setmode(_fileno(stdout), _O_BINARY);
    main_thread = GetCurrentThreadId();
    if (GetModuleHandleA(library_name)) stop("%s is already loaded", library_name);
    library = LoadLibraryA(library_name);
    if (!library) stop("%s does not load, %lu", library_name, GetLastError());
    const auto register_notification = reinterpret_cast<Register>(
        reinterpret_cast<void *>(GetProcAddress(GetModuleHandleA("ntdll.dll"), "LdrRegisterDllNotification")));
    if (!register_notification || register_notification(0, dll_notification, nullptr, &cookie))
        stop("no DLL notifications");
    cases[index].run();
    // Without the unloads of the exit.
    TerminateProcess(GetCurrentProcess(), CONTROLS_HOLD);
    return CONTROLS_HOLD;
}

// The exit code of the case, or STILL_ACTIVE when it hangs.
static DWORD run_child(unsigned index)
{
    STARTUPINFOA startup{};
    PROCESS_INFORMATION process;
    char path[MAX_PATH], command[MAX_PATH + 32];
    DWORD code = STILL_ACTIVE;
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    GetModuleFileNameA(nullptr, path, sizeof(path));
    snprintf(command, sizeof(command), "\"%s\" case %u", path, index);
    fflush(stdout);
    if (!CreateProcessA(nullptr, command, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &startup, &process))
        stop("CreateProcess failed, %lu", GetLastError());
    if (WaitForSingleObject(process.hProcess, case_timeout) == WAIT_OBJECT_0)
        GetExitCodeProcess(process.hProcess, &code);
    else
        TerminateProcess(process.hProcess, 1);
    WaitForSingleObject(process.hProcess, INFINITE);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

int main(int argc, char **argv)
{
    if (argc == 3 && !strcmp(argv[1], "case")) {
        const unsigned index = atoi(argv[2]);
        if (index >= std::size(cases)) return NOT_MEASURED;
        return run_case(index);
    }
    print_windows();
    print_version("ntdll.dll");
    printf("# program for %s\n",
#if defined(__aarch64__)
           "aarch64"
#elif defined(__x86_64__)
           "x86_64"
#else
           "i686"
#endif
    );
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    for (unsigned i = 0; i < std::size(cases); i++) {
        printf("\n%s\n", cases[i].title);
        const DWORD code = run_child(i);
        if (code == STILL_ACTIVE)
            printf("  THE PROCESS HANGS, ended after %lu s\n", case_timeout / 1000);
        else if (code != CONTROLS_HOLD)
            printf("  THE PROCESS ENDS with %#lx\n", code);
        if (!i && code != CONTROLS_HOLD) return CONTROL_FAILED;
        if (code == NOT_MEASURED) return NOT_MEASURED;
    }
    printf("\ncontrols failed: 0\n");
    return CONTROLS_HOLD;
}
