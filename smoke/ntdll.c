/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check system calls whose result, or cost, on an arm64
 * host has to match Windows although the host works differently:
 *
 *   selectors  every LDT selector below 0x100 through
 *              RtlWow64GetThreadSelectorEntry() (aarch64, x86_64) or
 *              NtQueryInformationThread(ThreadDescriptorTableEntry) (i686),
 *              and the ThreadDescriptorTableEntry query with a wrong length.
 *              The host has no LDT; Windows answers STATUS_UNSUCCESSFUL or
 *              STATUS_NO_LDT, and STATUS_INFO_LENGTH_MISMATCH, and leaves the
 *              returned length alone, as Wine's ntdll:wow64 test_selectors
 *              checks. ntdll answered STATUS_NOT_IMPLEMENTED (mach9 #198).
 *   grow       a palette grown from 4 to 8 MB with ResizePalette(), in
 *              GROW_MANY steps and in GROW_FEW. win32u's unix side keeps the
 *              entries in a block it grows with realloc() to the size asked
 *              for, so this times realloc() in native code, not the program's
 *              own heap, which never reaches it. In a process with 4K pages
 *              the kernel refuses to grow a block of over 2 MB in place, and
 *              libmalloc then copies it on every step, unless wine.app's
 *              winerealloc.dylib makes it grow by half. Metal's shader cache
 *              grows its index that way. Measured on an M5 Max, one copy, 8 at
 *              once, and 8 beside 18 busy loops, the fastest of GROW_ROUNDS
 *              each: with the library many steps take 1.9 to 4.2 times as long
 *              as few, 4.6 to 12 ms against 1.8 to 3.4 ms, without it 36 to 109
 *              times, 74 to 221 ms. GROW_MAX_RATIO is nearly 3 times the
 *              highest ratio of the one and a third of the lowest of the
 *              other.
 *   own-write  WriteProcessMemory(GetCurrentProcess()) into a page that is
 *              writable and executable and whose native code ran after the
 *              protect, three times. On aarch64 it is code of its own, changed
 *              by each write and run after it. On x86_64 it is the ARM64EC code
 *              of ntdll's RtlComputeCrc32, which FEX runs natively, written
 *              back unchanged and run after each write. macOS maps such a page
 *              either writable or executable, and Wine flips it on a fault, so
 *              the wineserver's write found it executable and failed with
 *              ERROR_PARTIAL_COPY (mach9 #196).
 *   own-write-handle  the same with a handle OpenProcess() gives for this
 *              process, writing the code unchanged on aarch64 too, and then a
 *              write through a handle without PROCESS_VM_WRITE, which has to
 *              fail with ERROR_ACCESS_DENIED.
 *   own-write-split  NtWriteVirtualMemory(GetCurrentProcess()) of SPLIT_SIZE
 *              bytes that run from a writable page into such a page, from a
 *              source SPLIT_SHIFT bytes after the destination, so that it
 *              overlaps the part in the writable page (aarch64 only). The
 *              wineserver writes that part, fails on the other page, and
 *              ntdll writes the rest after flipping it. The bytes have to be
 *              those of a single copy and the count the whole size. ntdll
 *              wrote the whole buffer again, from a source the first write had
 *              changed (mach9 #227).
 *   own-write-split-below  the same from a source SPLIT_SHIFT bytes before
 *              the destination, so that the rest ntdll writes starts in the
 *              part the wineserver wrote. ntdll read that rest after the first
 *              write had changed it (mach9 #227).
 *   exec-flip  FLIP_THREADS threads run the code of a page that goes from
 *              PAGE_EXECUTE_READ to PAGE_EXECUTE_READWRITE and back FLIP_ROUNDS
 *              times (aarch64 only), as WriteProcessMemory() does. The page is
 *              executable all the time, so none may fault. A thread that ran
 *              into it while macOS had it writable got an access violation when
 *              it was read-only again before Wine handled the fault (mach9
 *              #553). A call into a page without execute access still has to
 *              fault, once, and so does one to an address between two
 *              instructions of an executable page.
 *   other-write  WriteProcessMemory() into such a page of another process,
 *              WRITE_ROUNDS times, then NtWriteVirtualMemory() over OTHER_PAGES
 *              pages, of which the first and the last ran code. The other
 *              process has to run the new code, x86 code also without a flush
 *              of the instruction cache, and VirtualQueryEx() has to report
 *              the same before and after a write. The wineserver took a page
 *              that ran code for a read-only one and failed the write: for
 *              native code since macOS maps it executable (mach9 #527), for
 *              x86 code since FEX write-protects it to see writes (mach9
 *              #548). A handle with PROCESS_VM_WRITE alone is enough. A page
 *              the other process or this one made read-only still has to fail,
 *              with the bytes before it written.
 *   other-watch, other-watch-exec  the same calls into PAGE_READWRITE and
 *              PAGE_EXECUTE_READWRITE memory of another process that has a
 *              write watch, after ResetWriteWatch(). GetWriteWatch() there has
 *              to give exactly the pages written. Wine maps such pages
 *              read-only until their first write, so the write failed, or,
 *              into the executable ones, was not counted (mach9 #602).
 *   other-suspended  a write into such memory of a process whose only thread
 *              is suspended, and of one created suspended that never ran.
 *   other-rewrite  ReadFile() of the other process into such a page and
 *              NtWriteVirtualMemory() from this one, after a
 *              WriteProcessMemory() and another run of the code, also when it
 *              runs before the write gives the page its protection back. Both
 *              have to succeed, and to fail once the page is read-only by a
 *              protect of either process, also when the other one passes the
 *              flags of WriteProcessMemory(). A write into a page that is
 *              read-only for its program leaves it so. FEX write-protects a
 *              page whose x86 code ran, and Wine forgot at WriteProcessMemory()
 *              that the program can write it (mach9 #666).
 *   other-protect  the same after VirtualProtectEx() to
 *              PAGE_EXECUTE_READWRITE, a write, and VirtualProtectEx() back to
 *              the old protection, also when the code runs before the last
 *              call. The old protection and VirtualQueryEx() have to give
 *              PAGE_EXECUTE_READWRITE for a page whose code ran, in one region
 *              with the pages around it. Wine gave the protection of FEX's
 *              write trap, PAGE_EXECUTE_READ, and the page was read-only once
 *              it was put back (mach9 #674).
 *   other-protect-x86, other-protect-x64  the same calls of an aarch64 program
 *              on a page of an i686 and of an x86_64 one, whose program then
 *              puts new code there itself and calls it, with no system call in
 *              between (aarch64 only). The new code has to run, whatever this
 *              program did to the page before. A native program doesn't tell
 *              FEX that it changes a page, so Wine has to when it lifts a
 *              write trap, or the old code runs again (mach9 #674). A page
 *              this program makes read-only after such calls has to be
 *              read-only for the other one, whose store has to fault, also when
 *              FEX has no write trap on it because the other one stored into it
 *              last. FEX kept it writable, for a Wine that reported the trap's
 *              protection, and wasn't told without a trap.
 *              The other program is this one for that architecture, in the
 *              same directory.
 *   other-commit-x86, other-commit-x64  the same after VirtualAllocEx() and
 *              VirtualAlloc2() with MEM_COMMIT on such a page, which has its
 *              memory already and only gets the protection (mach9 #679).
 *   other-free-x86, other-free-x64  the same after VirtualFreeEx() of such a
 *              page, with MEM_DECOMMIT and with MEM_RELEASE, and new memory
 *              at its address (mach9 #679).
 *   other-exec-x86, other-exec-x64  the same after VirtualProtectEx() to
 *              PAGE_EXECUTE_READ, a run of the code, and VirtualProtectEx()
 *              back to PAGE_EXECUTE_READWRITE, for a page the other program
 *              ran as writable before and for one it didn't. FEX has no write
 *              trap to lose on a page that isn't writable (mach9 #679). When
 *              the other program makes such calls on itself, through a handle
 *              OpenProcess() gives, its work list has to stay as it is: FEX
 *              has them from the program, and would get them again later.
 *   other-unmap-x86, other-unmap-x64  a view of a section that this program maps
 *              into the other one, whose program runs its code, and unmaps
 *              again (aarch64 only). Then something new is at its address: a
 *              view or memory, from this program or the other one, a commit in a
 *              reservation, a view in the placeholder the unmap leaves. The
 *              program has to run the new code. Also after it wrote into the old
 *              view, and with a second view unmapped. An unmap puts nothing on
 *              the work list on Windows, so Wine tells FEX when something new is
 *              mapped there (mach9 #688).
 *   other-full-x86, other-full-x64  a page that this program makes read-only
 *              and, after more changes than the work list has entries, writable
 *              again, which the other one learns only as a request to drop all
 *              code (aarch64 only). New code that program puts there has to run,
 *              and in another page that was writable all the time. FEX dropped
 *              the code and kept what it knew of the pages (mach9 #687).
 *   own-watch  the same writes into watched memory of this process.
 *   own-read   ReadFile() into such a page, READ_ROUNDS times, while another
 *              thread runs the page's code: on aarch64 into the page's data
 *              after its code, on x86_64 the code's own bytes. NtReadFile()
 *              makes the buffer writable with a write of its own first, so the
 *              kernel's write found the page executable, and the read failed,
 *              only when the other thread flipped it back in between (mach9
 *              #196).
 *   watch-reply  NtQueryValueKey() of a value of REPLY_SMALL and of
 *              REPLY_LARGE bytes into memory with a write watch that was just
 *              reset. The data has to be right, exactly the pages it covers
 *              count as written, and a plain query after it gives its own
 *              data. macOS maps such pages read-only, the read of the
 *              wineserver's reply failed on them and ended the thread. The
 *              large reply is in more than one piece in the pipe, and a
 *              failed read there also loses a part of it (mach9 #526).
 *   exec-reply  the same queries into a page whose native code ran after it
 *              was made writable and executable (aarch64 only), and into a
 *              read-only page, which has to give STATUS_ACCESS_VIOLATION
 *              (mach9 #526).
 *   work-list  two entries put on a cross-process work list whose flush was
 *              requested while it was empty, then all taken off it, which has
 *              to give the two entries in their order and nothing else. A
 *              process that runs x86 code has such a list for the memory calls
 *              other processes make on it, and Wine requests the flush when no
 *              entry is free. The first entry kept the flush flag as its link,
 *              so the list's header came out as one more entry.
 *   bad-*      a memory call with a result pointer, or for bad-dirty an array
 *              of ranges, that is not accessible. It has to return
 *              STATUS_ACCESS_VIOLATION, and another thread has to get memory
 *              within ALLOC_MS after it. ntdll used the pointer while it held
 *              the lock of all memory calls, and the lock stayed taken
 *              (mach9 #663). bad-working-set makes the end of the array
 *              read-only during the call, which first clears and then sorts it,
 *              and tries again when that came too late.
 *   bad-context  SetThreadContext() of a thread on itself, from a context whose
 *              last part is on a page without access (not on x86_64, whose
 *              context the program's side of ntdll reads). It has to fail with
 *              ERROR_NOACCESS, and SuspendThread() and GetThreadContext() on
 *              the thread have to work after it, within SUSPEND_MS. ntdll puts
 *              off the signals that suspend a thread in the middle of the call,
 *              and a fault there would leave them put off (mach9 #737).
 *   exception-stack  a fault on a stack without room for the frame of the
 *              exception above a page that is read-only, not accessible or not
 *              committed, and on a stack pointer without memory or of 0, in
 *              another process each. It has to end with
 *              STATUS_ACCESS_VIOLATION within CHILD_MS. ntdll writes the frame
 *              in a signal handler. A fault there ended the thread alone, with
 *              exit code 1, or repeated forever when the exception was the same
 *              signal. In an i686 program wow64 writes the frame, and its fault
 *              was the next exception of the program, until the 64-bit stack
 *              was full (mach9 #723).
 *              The program's handler has to run when the stack pointer is in
 *              the guard page, also so low that the frame reaches into the
 *              reserved page below, when the page is under a write watch
 *              (aarch64 only), and when it ran code: macOS then maps it
 *              executable, or the x86 emulator has write-protected it.
 *              At the bottom of the stack, as in an overflow, the program goes
 *              on with the guard page (last-guard), and loses only the thread
 *              when the frame reaches the page below (last-page). x64 code
 *              ended the process. A stack of the program's own that is
 *              committed down to its base has no such page (own-stack). An
 *              exception of native code there lost the thread.
 *   stack-overflow  recursion until the stack overflows, in the main thread, in
 *              another one and in a fiber, in another process each. __except
 *              has to get STATUS_STACK_OVERFLOW, and after _resetstkoflw()
 *              again. 64-bit programs lost the thread, as less than 4K of the
 *              stack were left for the exception, and i686 ones with frames of
 *              more than about 2K (mach9 #742). In overflow-end a stack of the
 *              program's own overflows that is smaller than what ntdll keeps
 *              for the handling: the page behind it has to stay read-only.
 *              In overflow-guarantee the thread has asked for 64K with
 *              SetThreadStackGuarantee(), and the overflow has to come while
 *              they are left. It came with 12K left, and with frames of about
 *              4K an x86_64 program lost the thread (mach9 #723).
 *   mxcsr      the rounding mode, FTZ and DAZ of MXCSR in the context of a
 *              handled fault, and after the handler has changed them (i686 and
 *              x86_64 only). On x86_64 STMXCSR returned the value from before
 *              the fault (mach9 #723). The rounding mode that FLDCW sets, which
 *              shares a host register with it, must not appear in MXCSR.
 *   own-code   a function that runs for the first time while writes to
 *              executable memory raise exceptions (x86_64 only). The x86
 *              emulator writes the code it compiles for it, which is no
 *              write of the program and must not raise one. FEX's memory
 *              was only exempt where macOS has per-thread W^X memory (mach9
 *              #681).
 *   no-unwind  an exception raised below a function that has no unwind
 *              data, and on aarch64 one of the function itself, on the
 *              instruction after a call. There the function returns to itself
 *              for the unwinder: each exception is in another process, which
 *              has to end with its code within NO_UNWIND_MS. The search for a
 *              handler never got past such a function (mach9 #681). On x86_64
 *              the unwinder finds the caller on the stack, and the caller's
 *              handler has to run.
 *   linux-uname  ARM64 code of the program, called as a unix call, that makes
 *              Linux system calls with "svc #0". ntdll has to answer uname()
 *              with the strings below, which stay the same in every version,
 *              and other numbers with -ENOSYS. The process died of SIGSYS
 *              (mach9 #728). The code runs at an address where macOS took the
 *              low half, 24, for its own getuid(), and at one without a macOS
 *              call.
 *   globalroot  the program's own file, opened through GLOBALROOT, the link to
 *              the root of the object namespace, and through \GLOBAL??. ntdll
 *              took GLOBALROOT for a DOS device (mach9 #729).
 *   clock-order  CLOCK_THREADS threads that read NtQueryPerformanceCounter(),
 *              CLOCK_READS times each, and pass the newest value on in memory.
 *              None may get a value below one that was passed on before it
 *              asked. x86_64 programs read the CPU's counter for it instead of
 *              making a system call (mach9 #736).
 *   clock-agree-x86, clock-agree-x64  the same between this program, whose
 *              values are the system call's, and an i686 or x86_64 one
 *              (aarch64 only). A value may be one unit of 100 ns below: the
 *              CPU's counter and the one macOS reads can differ by that. A
 *              clock that is ahead or behind by more, and by more than the time
 *              a value takes from one program to the other, fails.
 *   clock-pointers  NtQueryPerformanceCounter() with result pointers that are
 *              NULL, not accessible, read-only, not aligned, half on a page
 *              without access, and on a guard page. It has to give the status
 *              of the system call.
 *   clock-counter  whether ntdll reads the CPU's counter instead of making the
 *              system call (x86_64 only). It has to where macOS's own clock is
 *              the counter, which macOS says in the page it maps into every
 *              process: not in a virtual machine, and not after a hibernation.
 *              ntdll then stores the result itself, so an exception handler of
 *              the program sees the fault of a bad pointer, which it does not
 *              when the system call stores it.
 *
 * An i686 program reaches no native code through its pointers, except that of
 * the unix call dispatcher. Its ntdll has no work list functions, and wow64
 * passes ntdll pointers of its own for all results but the page size of a write
 * watch. The cases that need these are not built there.
 *
 * The cases run in order, or just those named on the command line. Each
 * prints its name first. A failed case prints why and ends the process with
 * 1; the exit code is 0 only when every case passed. */

#include <malloc.h>
#include <stddef.h>
#include <stdio.h>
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

#define ThreadDescriptorTableEntry 6
#define STATUS_UNSUCCESSFUL ((LONG)0xc0000001)
#define STATUS_INFO_LENGTH_MISMATCH ((LONG)0xc0000004)
#define STATUS_NO_LDT ((LONG)0xc0000117)
#define STATUS_ACCESS_VIOLATION_ ((LONG)0xc0000005)
#define STATUS_PARTIAL_COPY_ ((LONG)0x8000000d)
#define STATUS_GUARD_PAGE_VIOLATION_ ((LONG)0x80000001)
/* What WriteProcessMemory() adds to the protection when it makes a page writable and when it puts the
 * protection back. llvm-mingw's winnt.h lacks the second. */
#ifndef PAGE_ENCLAVE_NO_CHANGE
#define PAGE_ENCLAVE_NO_CHANGE 0x20000000
#endif
#define REWRITE_FLAGS (PAGE_TARGETS_NO_UPDATE | PAGE_ENCLAVE_NO_CHANGE)
/* The argument that makes the program the other process of the other- cases, which takes orders from
 * the section whose handle follows, and how long an order may take */
#define OTHER_ARG "other-process"
#define OTHER_ORDER_MS 2000
#define OTHER_PAGES 3
#define WATCH_PAGES 6
#define ALLOC_MS 1000
#define SUSPEND_MS 5000
/* The argument that makes the program the process of no-unwind, the exception it raises, and its time */
#define NO_UNWIND_ARG "no-unwind-process"
#define NO_UNWIND_CODE 0xe0000681
#define NO_UNWIND_MS 2000
/* The same for exception-stack */
#define EXCEPTION_STACK_ARG "exception-stack-process"
#define CHILD_MS 5000
#define CHILD_HANDLED 42
#define CHILD_LOST 43
#define TEB_DEALLOCATION_STACK (sizeof(void *) == 8 ? 0x1478 : 0xe0c)
/* bad-working-set: the entries, enough to sort for milliseconds, their pages, and the tries */
#define SET_ENTRIES 0x10000
#define SET_PAGES 0x4000
#define SET_ROUNDS 50
#define FLIP_THREADS 4
#define FLIP_ROUNDS 2000
#define REPLY_SMALL 300
#define REPLY_LARGE 70000
#define REPLY_PAGES 32
#define WRITE_ROUNDS 3
#define READ_ROUNDS 2000
#define SPLIT_SIZE 32
#define SPLIT_SHIFT 8
/* grow: the size the block ends with, the steps, the rounds and the ratio that fails */
#define GROW_SIZE (8 << 20)
#define GROW_FEW 2
#define GROW_MANY 128
#define GROW_ROUNDS 5
#define GROW_MAX_RATIO 12.0
#define CLOCK_THREADS 4
#define CLOCK_READS 100000
#define CLOCK_RATE 10000000

static const char *current = "startup";

#define FAIL(...) do { \
        printf("wine-build smoke test: %s %s failed, line %d: ", ARCH, current, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
        TerminateProcess(GetCurrentProcess(), 1); \
    } while (0)

/* THREAD_DESCRIPTOR_INFORMATION, with the LDT_ENTRY as two words */
struct selector_info
{
    DWORD selector;
    DWORD entry[2];
};

static LONG (WINAPI *pNtQueryInformationThread)(HANDLE, int, void *, ULONG, ULONG *);
#ifndef __i386__
static LONG (WINAPI *pRtlWow64GetThreadSelectorEntry)(HANDLE, struct selector_info *, ULONG, ULONG *);
#endif

static void *ntdll_proc(const char *name)
{
    void *proc = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), name);

    if (!proc) FAIL("ntdll has no %s", name);
    return proc;
}

static LONG get_entry(struct selector_info *info, ULONG size, ULONG *retlen)
{
#ifdef __i386__
    return pNtQueryInformationThread(GetCurrentThread(), ThreadDescriptorTableEntry, info, size, retlen);
#else
    return pRtlWow64GetThreadSelectorEntry(GetCurrentThread(), info, size, retlen);
#endif
}

static void selectors(void)
{
    struct selector_info info;
    ULONG retlen;
    DWORD sel;
    LONG status;

    pNtQueryInformationThread = ntdll_proc("NtQueryInformationThread");
#ifndef __i386__
    pRtlWow64GetThreadSelectorEntry = ntdll_proc("RtlWow64GetThreadSelectorEntry");
#endif
    for (sel = 0; sel < 0x100; sel++)
    {
        if (!(sel & 4)) continue;
        memset(&info, 0, sizeof(info));
        info.selector = sel;
        retlen = 0xdeadbeef;
        status = get_entry(&info, sizeof(info), &retlen);
        if (status != STATUS_UNSUCCESSFUL && status != STATUS_NO_LDT)
            FAIL("selector %#lx: status %#lx, wanted %#lx or %#lx", sel, status, STATUS_UNSUCCESSFUL,
                 STATUS_NO_LDT);
        if (retlen != 0xdeadbeef) FAIL("selector %#lx: returned length set to %lu", sel, retlen);
    }

    info.selector = 0x0f;
    retlen = 0xdeadbeef;
    status = pNtQueryInformationThread(GetCurrentThread(), ThreadDescriptorTableEntry, &info, sizeof(info) - 1,
                                       &retlen);
    if (status != STATUS_INFO_LENGTH_MISMATCH || retlen != 0xdeadbeef)
        FAIL("length %u: status %#lx, returned length %lu, wanted %#lx and no length", (unsigned int)sizeof(info) - 1,
             status, retlen, STATUS_INFO_LENGTH_MISMATCH);
}

#define X86_CODE_SIZE 6
/* mov eax, value; ret */
static void put_x86_code(void *code, int value)
{
    ((BYTE *)code)[0] = 0xb8;
    memcpy((BYTE *)code + 1, &value, sizeof(value));
    ((BYTE *)code)[5] = 0xc3;
}

#if defined(__aarch64__) && !defined(__arm64ec__)
#define CODE_SIZE 8
#define CODE_NEEDS_FLUSH 1
/* mov w0, #value; ret */
static void put_code(void *code, int value)
{
    ((UINT32 *)code)[0] = 0x52800000 | (value << 5);
    ((UINT32 *)code)[1] = 0xd65f03c0;
}
#else
#define CODE_SIZE X86_CODE_SIZE
#define CODE_NEEDS_FLUSH 0
static void put_code(void *code, int value)
{
    put_x86_code(code, value);
}
#endif

typedef LONG (WINAPI *write_fn)(HANDLE, void *, const void *, SIZE_T, SIZE_T *);

/* What the other process is told to do, in a section both map. The handles are inherited, so they have
 * the same value there. */
enum order_type { ORDER_RUN, ORDER_PROTECT, ORDER_RESET, ORDER_GET, ORDER_READ, ORDER_REWRITE, ORDER_CALLS, ORDER_STORE,
                  ORDER_MAP, ORDER_ALLOC, ORDER_CLOCK };

/* a field that is in the same place for 32-bit and 64-bit programs */
#define SHARED(type, name) union { type name; UINT64 name##_shared; }

struct order
{
    SHARED(HANDLE, parent);
    SHARED(HANDLE, go);
    SHARED(HANDLE, done);
    SHARED(BYTE *, addr);
    SHARED(SIZE_T, size);
    SHARED(HANDLE, section);
    volatile LONG64 clock;    /* the newest value of the clock-agree cases */
    enum order_type type;
    DWORD prot;
    int value;                /* of the code to put there */
    DWORD result;             /* what the code returned, or the error */
    ULONG_PTR count;          /* the written pages, only between programs of one architecture */
    void *pages[WATCH_PAGES];
};

static struct
{
    HANDLE job, process, thread;
    struct order *order;
} other;

/* reads the start of this program's file into the memory, and gives the error */
static DWORD read_file(BYTE *addr, DWORD size)
{
    char exe[MAX_PATH];
    HANDLE file;
    DWORD error, done = 0;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    file = CreateFileA(exe, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return GetLastError();
    error = ReadFile(file, addr, size, &done, NULL) ? 0 : GetLastError();
    if (!error && (done != size || addr[0] != 'M' || addr[1] != 'Z')) error = ERROR_READ_FAULT;
    CloseHandle(file);
    return error;
}

static BOOL commit_page(HANDLE process, BYTE *page, DWORD prot, BOOL extended)
{
    void *(WINAPI *alloc2)(HANDLE, void *, SIZE_T, ULONG, ULONG, void *, ULONG) =
        (void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "VirtualAlloc2");

    if (extended) return alloc2(process, page, 0x1000, MEM_COMMIT, prot, NULL, 0) == page;
    return VirtualAllocEx(process, page, 0x1000, MEM_COMMIT, prot) == page;
}

/* memory calls of this process on its own page, through a handle that isn't GetCurrentProcess() */
static DWORD call_own(BYTE *page)
{
    HANDLE process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, GetCurrentProcessId());
    DWORD old;

    if (!process || !VirtualProtectEx(process, page, 0x1000, PAGE_EXECUTE_READ, &old) ||
        !commit_page(process, page, PAGE_EXECUTE_READ, FALSE) || !commit_page(process, page, PAGE_EXECUTE_READ, TRUE) ||
        !VirtualFreeEx(process, page, 0x1000, MEM_DECOMMIT) || !CloseHandle(process))
        return GetLastError() ? GetLastError() : ERROR_INVALID_FUNCTION;
    return 0;
}

static BYTE *volatile store_page;
static volatile LONG store_faults;

/* makes the page writable, so that the store that faulted goes through when it runs again */
static LONG CALLBACK store_fault(EXCEPTION_POINTERS *ptrs)
{
    EXCEPTION_RECORD *rec = ptrs->ExceptionRecord;
    DWORD old;

    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->ExceptionInformation[0] != 1 ||
        (rec->ExceptionInformation[1] & ~(ULONG_PTR)0xfff) != (ULONG_PTR)store_page)
        return EXCEPTION_CONTINUE_SEARCH;
    store_faults++;
    VirtualProtect(store_page, 0x1000, PAGE_EXECUTE_READWRITE, &old);
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* how many access violations a store of this program into the page takes */
static DWORD count_faults(BYTE *page)
{
    void *handler = AddVectoredExceptionHandler(TRUE, store_fault);

    store_page = page;
    store_faults = 0;
    ((volatile BYTE *)page)[0x800] = 1;
    RemoveVectoredExceptionHandler(handler);
    return store_faults;
}

/* Reads the clock and passes the newest value on in *newest. Returns by how much a value was below one
 * that was there before the read, in units of 100 ns, when that is more than <slack>, or 0. */
static DWORD read_clock(volatile LONG64 *newest, int slack)
{
    LONG (WINAPI *query)(LARGE_INTEGER *, LARGE_INTEGER *) = ntdll_proc("NtQueryPerformanceCounter");
    LARGE_INTEGER now;
    LONG64 before;
    int i;

    for (i = 0; i < CLOCK_READS; i++)
    {
        before = InterlockedCompareExchange64(newest, 0, 0);
        if (query(&now, NULL)) return ~0u;
        if (now.QuadPart < before - slack) return min(before - now.QuadPart, ~0u);
        InterlockedCompareExchange64(newest, now.QuadPart, before);
    }
    return 0;
}

static void carry_out(struct order *order)
{
    ULONG page_size;
    DWORD old;

    order->result = 0;
    switch (order->type)
    {
    case ORDER_RUN:
        order->result = ((int (*)(void))order->addr)();
        break;
    case ORDER_PROTECT:
        if (!VirtualProtect(order->addr, order->size, order->prot, &old)) order->result = GetLastError();
        break;
    case ORDER_RESET:
        order->result = ResetWriteWatch(order->addr, order->size);
        break;
    case ORDER_GET:
        order->count = WATCH_PAGES;
        order->result = GetWriteWatch(0, order->addr, order->size, order->pages, &order->count, &page_size);
        break;
    case ORDER_READ:
        order->result = read_file(order->addr, order->size);
        break;
    case ORDER_REWRITE:
        put_code(order->addr, order->value);
        order->result = ((int (*)(void))order->addr)();
        break;
    case ORDER_CALLS:
        order->result = call_own(order->addr);
        break;
    case ORDER_STORE:
        order->result = count_faults(order->addr);
        break;
    case ORDER_MAP:
        if (MapViewOfFileEx(order->section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, 0, order->addr) != order->addr)
            order->result = GetLastError();
        break;
    case ORDER_CLOCK:
        order->result = read_clock(&order->clock, 1);
        break;
    case ORDER_ALLOC:
        if (VirtualAlloc(order->addr, order->size, MEM_RESERVE | MEM_COMMIT, order->prot) != order->addr)
            order->result = GetLastError();
        break;
    }
}

static int other_main(HANDLE section)
{
    struct order *order = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0);
    HANDLE waits[2];

    if (!order) return 1;
    waits[0] = order->go;
    waits[1] = order->parent;
    while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0)
    {
        carry_out(order);
        SetEvent(order->done);
    }
    return 0;
}

/* starts the program as the other process, in a job that ends it with this one */
static void start_program(const char *exe, DWORD flags)
{
    SECURITY_ATTRIBUTES inherit = { sizeof(inherit), NULL, TRUE };
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit;
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    char cmd[64];
    HANDLE section;

    memset(&limit, 0, sizeof(limit));
    limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!(other.job = CreateJobObjectA(NULL, NULL)) ||
        !SetInformationJobObject(other.job, JobObjectExtendedLimitInformation, &limit, sizeof(limit)))
        FAIL("the job: error %lu", GetLastError());
    if (!(section = CreateFileMappingA(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, sizeof(*other.order), NULL)) ||
        !(other.order = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0)))
        FAIL("the section: error %lu", GetLastError());
    if (!(other.order->go = CreateEventA(&inherit, FALSE, FALSE, NULL)) ||
        !(other.order->done = CreateEventA(&inherit, FALSE, FALSE, NULL)) ||
        !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &other.order->parent,
                         SYNCHRONIZE, TRUE, 0))
        FAIL("the handles: error %lu", GetLastError());
    sprintf(cmd, "ntdll " OTHER_ARG " %lu", HandleToUlong(section));
    if (!CreateProcessA(exe, cmd, NULL, NULL, TRUE, flags | CREATE_SUSPENDED, NULL, NULL, &si, &pi))
        FAIL("CreateProcess of %s: error %lu", exe, GetLastError());
    if (!AssignProcessToJobObject(other.job, pi.hProcess)) FAIL("AssignProcessToJobObject: error %lu", GetLastError());
    if (!(flags & CREATE_SUSPENDED)) ResumeThread(pi.hThread);
    CloseHandle(section);
    other.process = pi.hProcess;
    other.thread = pi.hThread;
}

static void start_other(DWORD flags)
{
    char exe[MAX_PATH];

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    start_program(exe, flags);
}

static void end_other(void)
{
    TerminateProcess(other.process, 0);
    WaitForSingleObject(other.process, OTHER_ORDER_MS);
    CloseHandle(other.order->go);
    CloseHandle(other.order->done);
    CloseHandle(other.order->parent);
    UnmapViewOfFile(other.order);
    CloseHandle(other.thread);
    CloseHandle(other.process);
    CloseHandle(other.job);
}

static DWORD order_other(enum order_type type, BYTE *addr, SIZE_T size, DWORD prot)
{
    other.order->type = type;
    other.order->addr = addr;
    other.order->size = size;
    other.order->prot = prot;
    SetEvent(other.order->go);
    if (WaitForSingleObject(other.order->done, OTHER_ORDER_MS)) FAIL("the other process does not answer order %d", type);
    if (type != ORDER_RUN && type != ORDER_READ && type != ORDER_REWRITE && type != ORDER_STORE && other.order->result)
        FAIL("order %d in the other process: error %lu", type, other.order->result);
    return other.order->result;
}

static void run_other(BYTE *addr, DWORD want)
{
    DWORD got = order_other(ORDER_RUN, addr, 0, 0);

    if (got != want) FAIL("code at %p of the other process returned %lu, wanted %lu", addr, got, want);
}

/* a write that has to give the status and the count, and to put exactly that many bytes there */
static void check_write(int line, HANDLE process, BYTE *addr, const BYTE *data, SIZE_T size, LONG want, SIZE_T want_size)
{
    static BYTE got[OTHER_PAGES * 0x1000];
    write_fn write = ntdll_proc("NtWriteVirtualMemory");
    SIZE_T written = 0xdead, done;
    LONG status = write(process, addr, data, size, &written);

    if (status != want || written != want_size)
        FAIL("the write of line %d to %p: status %#lx, %lu bytes, wanted %#lx, %lu bytes", line, addr, status,
             (ULONG)written, want, (ULONG)want_size);
    if (!ReadProcessMemory(other.process ? other.process : GetCurrentProcess(), addr, got, want_size, &done))
        FAIL("ReadProcessMemory at %p: error %lu", addr, GetLastError());
    if (memcmp(got, data, want_size)) FAIL("the write of line %d to %p: wrong data", line, addr);
}

static BYTE *alloc_other(SIZE_T size, DWORD type, DWORD prot)
{
    BYTE *addr = VirtualAllocEx(other.process, NULL, size, MEM_RESERVE | MEM_COMMIT | type, prot);

    if (!addr) FAIL("VirtualAllocEx: error %lu", GetLastError());
    return addr;
}

static DWORD query_other(BYTE *addr)
{
    MEMORY_BASIC_INFORMATION info;

    if (!VirtualQueryEx(other.process, addr, &info, sizeof(info))) FAIL("VirtualQueryEx: error %lu", GetLastError());
    return info.Protect;
}

static void other_write(void)
{
    static BYTE data[OTHER_PAGES * 0x1000];
    DWORD old, prots[OTHER_PAGES], prot;
    BYTE *page, *last, code[CODE_SIZE];
    HANDLE writer;
    SIZE_T written;
    int round, i;

    start_other(0);
    page = alloc_other(sizeof(data), 0, PAGE_EXECUTE_READWRITE);
    last = page + sizeof(data) - 0x1000;
    if (!(writer = OpenProcess(PROCESS_VM_WRITE, FALSE, GetProcessId(other.process))))
        FAIL("OpenProcess: error %lu", GetLastError());
    /* NtWriteVirtualMemory() alone first: WriteProcessMemory() queries the page and may change its protection */
    for (round = 0; round <= WRITE_ROUNDS; round++)
    {
        memset(data, 0x10 + round, sizeof(data));
        put_code(data, round);
        put_code(data + sizeof(data) - 0x1000, round + 100);
        for (i = 0; i < OTHER_PAGES; i++) prots[i] = query_other(page + i * 0x1000);
        if (round < WRITE_ROUNDS) check_write(__LINE__, other.process, page, data, sizeof(data), 0, sizeof(data));
        else check_write(__LINE__, writer, page, data, sizeof(data), 0, sizeof(data));
        for (i = 0; i < OTHER_PAGES; i++)
            if ((prot = query_other(page + i * 0x1000)) != prots[i])
                FAIL("round %d: page %d has protection %#lx after the write, %#lx before", round, i, prot, prots[i]);
        if (CODE_NEEDS_FLUSH || !(round & 1)) FlushInstructionCache(other.process, page, sizeof(data));
        run_other(page, round);
        run_other(last, round + 100);
    }

    /* read-only by the choice of the other process, then of this one */
    order_other(ORDER_PROTECT, last, 0x1000, PAGE_EXECUTE_READ);
    memset(data, 0x20, sizeof(data));
    check_write(__LINE__, other.process, last - 0x1000, data, 0x1000 + CODE_SIZE, STATUS_PARTIAL_COPY_, 0x1000);
    check_write(__LINE__, other.process, last, data, CODE_SIZE, STATUS_PARTIAL_COPY_, 0);
    run_other(last, WRITE_ROUNDS + 100);
    if (!VirtualProtectEx(other.process, page, 0x1000, PAGE_READONLY, &old))
        FAIL("VirtualProtectEx: error %lu", GetLastError());
    check_write(__LINE__, other.process, page, data, CODE_SIZE, STATUS_PARTIAL_COPY_, 0);
    CloseHandle(writer);

    page = alloc_other(0x1000, 0, PAGE_EXECUTE_READWRITE);
    for (round = 0; round <= WRITE_ROUNDS; round++)
    {
        put_code(code, round);
        if (!WriteProcessMemory(other.process, page, code, sizeof(code), &written) || written != sizeof(code))
            FAIL("round %d: WriteProcessMemory to %p: error %lu, %lu bytes", round, page, GetLastError(), (ULONG)written);
        FlushInstructionCache(other.process, page, sizeof(code));
        run_other(page, round);
    }
    end_other();
}

/* the pages with a bit in want, and no others, have to count as written */
static void check_watch(int line, const BYTE *base, void **pages, ULONG_PTR count, unsigned int want)
{
    unsigned int got = 0;
    ULONG_PTR i;

    for (i = 0; i < count; i++) got |= 1u << (((BYTE *)pages[i] - base) / 0x1000);
    if (got != want) FAIL("line %d: the pages %#x count as written, wanted %#x", line, got, want);
}

static void check_other_watch(int line, BYTE *base, unsigned int want)
{
    order_other(ORDER_GET, base, WATCH_PAGES * 0x1000, 0);
    check_watch(line, base, other.order->pages, other.order->count, want);
}

static void write_watched(DWORD prot)
{
    BYTE *base, data[16], code[CODE_SIZE];
    SIZE_T written;

    memset(data, 0x5a, sizeof(data));
    start_other(0);
    base = alloc_other(WATCH_PAGES * 0x1000, MEM_WRITE_WATCH, prot);
    check_write(__LINE__, other.process, base, data, sizeof(data), 0, sizeof(data));
    check_other_watch(__LINE__, base, 0x01);
    order_other(ORDER_RESET, base, WATCH_PAGES * 0x1000, 0);
    check_write(__LINE__, other.process, base + 0x1ff8, data, sizeof(data), 0, sizeof(data));
    check_other_watch(__LINE__, base, 0x06);
    /* from a page that is written already into one that is not */
    check_write(__LINE__, other.process, base + 0x2ff8, data, sizeof(data), 0, sizeof(data));
    check_other_watch(__LINE__, base, 0x0e);
    order_other(ORDER_RESET, base, WATCH_PAGES * 0x1000, 0);
    if (!WriteProcessMemory(other.process, base + 0x1000, data, sizeof(data), &written) || written != sizeof(data))
        FAIL("WriteProcessMemory to %p: error %lu, %lu bytes", base, GetLastError(), (ULONG)written);
    check_other_watch(__LINE__, base, 0x02);
    /* a page that ran code */
    if (prot == PAGE_EXECUTE_READWRITE)
    {
        put_code(code, 1);
        check_write(__LINE__, other.process, base, code, sizeof(code), 0, sizeof(code));
        FlushInstructionCache(other.process, base, sizeof(code));
        run_other(base, 1);
        order_other(ORDER_RESET, base, WATCH_PAGES * 0x1000, 0);
        check_other_watch(__LINE__, base, 0);
        put_code(code, 2);
        check_write(__LINE__, other.process, base, code, sizeof(code), 0, sizeof(code));
        FlushInstructionCache(other.process, base, sizeof(code));
        check_other_watch(__LINE__, base, 0x01);
        run_other(base, 2);
    }
    /* the write ends at a read-only page, and only what it wrote counts */
    order_other(ORDER_PROTECT, base + 0x4000, 0x1000, PAGE_READONLY);
    order_other(ORDER_RESET, base, WATCH_PAGES * 0x1000, 0);
    check_write(__LINE__, other.process, base + 0x3ff8, data, sizeof(data), STATUS_PARTIAL_COPY_, 8);
    check_other_watch(__LINE__, base, 0x08);
    end_other();
}

static void other_watch(void)
{
    write_watched(PAGE_READWRITE);
}

static void other_watch_exec(void)
{
    write_watched(PAGE_EXECUTE_READWRITE);
}

static void other_suspended(void)
{
    BYTE *base, data[16];

    memset(data, 0x5a, sizeof(data));
    start_other(0);
    base = alloc_other(WATCH_PAGES * 0x1000, MEM_WRITE_WATCH, PAGE_READWRITE);
    order_other(ORDER_RESET, base, WATCH_PAGES * 0x1000, 0);
    if (SuspendThread(other.thread)) FAIL("SuspendThread: error %lu", GetLastError());
    check_write(__LINE__, other.process, base + 0x1ff8, data, sizeof(data), 0, sizeof(data));
    ResumeThread(other.thread);
    check_other_watch(__LINE__, base, 0x06);
    end_other();

    start_other(CREATE_SUSPENDED);
    base = alloc_other(WATCH_PAGES * 0x1000, MEM_WRITE_WATCH, PAGE_READWRITE);
    check_write(__LINE__, other.process, base + 0x1ff8, data, sizeof(data), 0, sizeof(data));
    ResumeThread(other.thread);
    check_other_watch(__LINE__, base, 0x06);
    end_other();
}

static DWORD protect_other(BYTE *page, DWORD prot)
{
    DWORD old;

    if (!VirtualProtectEx(other.process, page, 0x1000, prot, &old))
        FAIL("VirtualProtectEx to %#lx: error %lu", prot, GetLastError());
    return old;
}

/* new code for the page, which then runs */
static void rewrite_other(BYTE *page, int value)
{
    BYTE code[CODE_SIZE];
    SIZE_T written;

    put_code(code, value);
    if (!WriteProcessMemory(other.process, page, code, sizeof(code), &written) || written != sizeof(code))
        FAIL("WriteProcessMemory of code %d: error %lu, %lu bytes", value, GetLastError(), (ULONG)written);
    FlushInstructionCache(other.process, page, sizeof(code));
    run_other(page, value);
}

/* the same with the calls of WriteProcessMemory(), and the code runs before the last of them */
static void rewrite_running(BYTE *page, int value)
{
    DWORD old = protect_other(page, PAGE_EXECUTE_READWRITE | REWRITE_FLAGS);
    BYTE code[CODE_SIZE];

    put_code(code, value);
    check_write(__LINE__, other.process, page, code, sizeof(code), 0, sizeof(code));
    FlushInstructionCache(other.process, page, sizeof(code));
    run_other(page, value);
    protect_other(page, old | REWRITE_FLAGS);
    run_other(page, value);
}

/* the page has to be writable, or read-only, for a read of the other process and a write of this one */
static void check_page(int line, BYTE *page, BOOL writable)
{
    DWORD error = order_other(ORDER_READ, page + 0x800, 64, 0), want = writable ? 0 : ERROR_NOACCESS;
    BYTE code[CODE_SIZE];

    if (error != want) FAIL("line %d: ReadFile gives error %lu, wanted %lu", line, error, want);
    put_code(code, line);
    check_write(line, other.process, page, code, sizeof(code), writable ? 0 : STATUS_PARTIAL_COPY_,
                writable ? sizeof(code) : 0);
    if (!writable) return;
    FlushInstructionCache(other.process, page, sizeof(code));
    run_other(page, line);
}

static void other_rewrite(void)
{
    BYTE *page;

    start_other(0);
    page = alloc_other(0x1000, 0, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 1);
    rewrite_other(page, 2);
    check_page(__LINE__, page, TRUE);
    rewrite_running(page, 3);
    check_page(__LINE__, page, TRUE);

    /* read-only by the choice of the other process, also after a write into the page */
    rewrite_other(page, 4);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_READONLY);
    check_page(__LINE__, page, FALSE);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READ);
    check_page(__LINE__, page, FALSE);
    rewrite_other(page, 5);
    check_page(__LINE__, page, FALSE);
    rewrite_running(page, 6);
    check_page(__LINE__, page, FALSE);

    /* with the flags in its own calls */
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 7);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READ | REWRITE_FLAGS);
    check_page(__LINE__, page, FALSE);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 8);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE | REWRITE_FLAGS);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READ | REWRITE_FLAGS);
    check_page(__LINE__, page, FALSE);

    /* by the choice of this process */
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 9);
    protect_other(page, PAGE_EXECUTE_READ);
    check_page(__LINE__, page, FALSE);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 10);
    protect_other(page, PAGE_READONLY);
    check_page(__LINE__, page, FALSE);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 11);
    protect_other(page, PAGE_EXECUTE_READWRITE | REWRITE_FLAGS);
    protect_other(page, PAGE_READONLY | REWRITE_FLAGS);
    check_page(__LINE__, page, FALSE);
    end_other();
}

/* a write into the page as patchers do it, with the old protection that has to be reported */
static void patch_other(BYTE *page, int value, DWORD want, BOOL run_before)
{
    BYTE code[CODE_SIZE];
    DWORD old = protect_other(page, PAGE_EXECUTE_READWRITE), prot;

    if (old != want) FAIL("code %d: the old protection is %#lx, wanted %#lx", value, old, want);
    put_code(code, value);
    check_write(__LINE__, other.process, page, code, sizeof(code), 0, sizeof(code));
    FlushInstructionCache(other.process, page, sizeof(code));
    if (run_before) run_other(page, value);
    if ((prot = protect_other(page, old)) != PAGE_EXECUTE_READWRITE)
        FAIL("code %d: the protection before the last change is %#lx", value, prot);
    run_other(page, value);
}

static void other_protect(void)
{
    MEMORY_BASIC_INFORMATION info;
    BYTE *base, *page;
    int i;

    start_other(0);
    base = alloc_other(OTHER_PAGES * 0x1000, 0, PAGE_EXECUTE_READWRITE);
    page = base + 0x1000;
    rewrite_other(page, 1);
    for (i = 0; i < 2; i++)
    {
        if (!VirtualQueryEx(other.process, base + i * 0x1000, &info, sizeof(info)))
            FAIL("VirtualQueryEx: error %lu", GetLastError());
        if (info.Protect != PAGE_EXECUTE_READWRITE || info.RegionSize != (OTHER_PAGES - i) * 0x1000)
            FAIL("page %d: protection %#lx, region size %#lx", i, info.Protect, (ULONG)info.RegionSize);
    }
    patch_other(page, 2, PAGE_EXECUTE_READWRITE, FALSE);
    check_page(__LINE__, page, TRUE);
    patch_other(page, 3, PAGE_EXECUTE_READWRITE, TRUE);
    check_page(__LINE__, page, TRUE);

    /* read-only by the choice of this process, after such a write and before one */
    rewrite_other(page, 4);
    protect_other(page, PAGE_EXECUTE_READ);
    run_other(page, 4);
    check_page(__LINE__, page, FALSE);
    patch_other(page, 5, PAGE_EXECUTE_READ, FALSE);
    check_page(__LINE__, page, FALSE);
    patch_other(page, 6, PAGE_EXECUTE_READ, TRUE);
    check_page(__LINE__, page, FALSE);

    /* by the choice of the other process */
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READWRITE);
    rewrite_other(page, 7);
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READ);
    check_page(__LINE__, page, FALSE);
    patch_other(page, 8, PAGE_EXECUTE_READ, TRUE);
    check_page(__LINE__, page, FALSE);
    end_other();
}

#if defined(__aarch64__) && !defined(__arm64ec__)
/* the other program puts new code in the page, twice, and calls it each time */
static void check_own_rewrite(int line, BYTE *page, int *value)
{
    DWORD got;
    int i;

    for (i = 0; i < 2; i++)
    {
        other.order->value = ++*value;
        got = order_other(ORDER_REWRITE, page, 0, 0);
        if (got != *value) FAIL("line %d: new code %d of the other process returned %lu", line, *value, got);
    }
}

/* starts this program for another architecture, and returns a page of it */
static BYTE *start_x86(const char *arch)
{
    char exe[MAX_PATH], *name;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (!(name = strstr(exe, ARCH ".exe"))) FAIL("the name of %s doesn't end in " ARCH ".exe", exe);
    sprintf(name, "%s.exe", arch);
    start_program(exe, 0);
    return alloc_other(0x1000, 0, PAGE_EXECUTE_READWRITE);
}

static void write_x86_code(BYTE *page, int value)
{
    BYTE code[X86_CODE_SIZE];
    SIZE_T done;

    put_x86_code(code, value);
    if (!WriteProcessMemory(other.process, page, code, sizeof(code), &done))
        FAIL("WriteProcessMemory: error %lu", GetLastError());
}

static void protect_x86(const char *arch)
{
    BYTE *page = start_x86(arch), code[X86_CODE_SIZE];
    int value = 0, round;
    SIZE_T done;
    DWORD old;

    check_own_rewrite(__LINE__, page, &value);

    /* one change and back, then two before the other program runs again */
    for (round = 1; round <= 2; round++)
    {
        int i;

        for (i = 0; i < round; i++)
        {
            if ((old = protect_other(page, PAGE_EXECUTE_READWRITE)) != PAGE_EXECUTE_READWRITE)
                FAIL("round %d: the old protection is %#lx", round, old);
            if (!ReadProcessMemory(other.process, page, code, sizeof(code), &done))
                FAIL("ReadProcessMemory: error %lu", GetLastError());
            protect_other(page, old);
        }
        check_own_rewrite(__LINE__, page, &value);
    }

    /* the code runs before the change back, so FEX has trapped the page again by then */
    old = protect_other(page, PAGE_EXECUTE_READWRITE);
    run_other(page, value);
    protect_other(page, old);
    check_own_rewrite(__LINE__, page, &value);

    /* with a write in between, whose code runs before the other program puts its own there, or not */
    for (round = 0; round < 2; round++)
    {
        old = protect_other(page, PAGE_EXECUTE_READWRITE);
        write_x86_code(page, ++value);
        protect_other(page, old);
        if (round) run_other(page, value);
        check_own_rewrite(__LINE__, page, &value);
    }

    /* by way of a protection that isn't writable, and of one that isn't executable */
    protect_other(page, PAGE_EXECUTE_READ);
    protect_other(page, PAGE_EXECUTE_READWRITE);
    check_own_rewrite(__LINE__, page, &value);
    protect_other(page, PAGE_READWRITE);
    protect_other(page, PAGE_EXECUTE_READWRITE);
    check_own_rewrite(__LINE__, page, &value);

    /* a store of the other program, whose code ran after the last change, or not since the one before */
    for (round = 0; round < 2; round++)
    {
        if (order_other(ORDER_STORE, page, 0, 0)) FAIL("round %d: a store into the writable page faults", round);
        run_other(page, value);
        if (!round)
        {
            protect_other(page, PAGE_EXECUTE_READWRITE);
            run_other(page, value);
        }
        protect_other(page, PAGE_EXECUTE_READ);
        if (order_other(ORDER_STORE, page, 0, 0) != 1)
            FAIL("round %d: %lu faults of a store into the read-only page, wanted 1", round, other.order->result);
        check_own_rewrite(__LINE__, page, &value);
    }

    /* the other program's last access is a store, for which FEX lifted its trap, so it only knows the page as writable */
    for (round = 0; round < 2; round++)
    {
        if (order_other(ORDER_STORE, page, 0, 0)) FAIL("round %d: a store into the writable page faults", round);
        protect_other(page, round ? PAGE_READONLY : PAGE_EXECUTE_READ);
        if (order_other(ORDER_STORE, page, 0, 0) != 1)
            FAIL("round %d: %lu faults of a store into the page made read-only without a trap, wanted 1", round,
                 other.order->result);
        check_own_rewrite(__LINE__, page, &value);
    }
    end_other();
}

static void other_protect_x86(void)
{
    protect_x86("i686");
}

static void other_protect_x64(void)
{
    protect_x86("x86_64");
}

static void commit_other(BYTE *page, DWORD prot, BOOL extended)
{
    if (!commit_page(other.process, page, prot, extended))
        FAIL("a commit with %#lx at %p: error %lu", prot, page, GetLastError());
}

static void commit_x86(const char *arch)
{
    BYTE *page = start_x86(arch);
    int value = 0, i;

    check_own_rewrite(__LINE__, page, &value);
    /* with each call, for a page that is writable, and for one whose code ran while it was not */
    for (i = 0; i < 4; i++)
    {
        if (i & 1)
        {
            commit_other(page, PAGE_EXECUTE_READ, i / 2);
            run_other(page, value);
        }
        commit_other(page, PAGE_EXECUTE_READWRITE, i / 2);
        check_own_rewrite(__LINE__, page, &value);
    }
    /* made read-only when the other program's last access was a store, as in protect_x86() */
    for (i = 0; i < 2; i++)
    {
        if (order_other(ORDER_STORE, page, 0, 0)) FAIL("round %d: a store into the writable page faults", i);
        commit_other(page, PAGE_EXECUTE_READ, i);
        if (order_other(ORDER_STORE, page, 0, 0) != 1)
            FAIL("round %d: %lu faults of a store into the page made read-only without a trap, wanted 1", i,
                 other.order->result);
        check_own_rewrite(__LINE__, page, &value);
    }
    end_other();
}

static void other_commit_x86(void)
{
    commit_x86("i686");
}

static void other_commit_x64(void)
{
    commit_x86("x86_64");
}

static void free_x86(const char *arch)
{
    static const struct { DWORD type; SIZE_T size; } frees[] =
        { { MEM_DECOMMIT, 0x1000 }, { MEM_DECOMMIT, 0 }, { MEM_RELEASE, 0 } };
    BYTE *page = start_x86(arch);
    int value = 0, i;

    check_own_rewrite(__LINE__, page, &value);
    /* each of them for a page that is writable, and for one whose code ran while it was not */
    for (i = 0; i < 6; i++)
    {
        DWORD type = frees[i / 2].type;

        if (i & 1)
        {
            protect_other(page, PAGE_EXECUTE_READ);
            run_other(page, value);
        }
        if (!VirtualFreeEx(other.process, page, frees[i / 2].size, type))
            FAIL("VirtualFreeEx with %#lx: error %lu", type, GetLastError());
        if (VirtualAllocEx(other.process, page, 0x1000, type == MEM_RELEASE ? MEM_RESERVE | MEM_COMMIT : MEM_COMMIT,
                           PAGE_EXECUTE_READWRITE) != page)
            FAIL("new memory after VirtualFreeEx with %#lx: error %lu", type, GetLastError());
        check_own_rewrite(__LINE__, page, &value);
    }
    end_other();
}

static void other_free_x86(void)
{
    free_x86("i686");
}

static void other_free_x64(void)
{
    free_x86("x86_64");
}

static void exec_x86(const char *arch)
{
    static const DWORD between[] = { PAGE_EXECUTE_READ, PAGE_READWRITE, PAGE_NOACCESS };
    void (WINAPI *open_list)(HANDLE, HANDLE *, void **) = ntdll_proc("RtlOpenCrossProcessEmulatorWorkConnection");
    BYTE *page = start_x86(arch);
    int value = 0, i;
    HANDLE section;
    UINT before;
    void *list;

    /* the first time the other program knows the page only as read-only */
    write_x86_code(page, ++value);
    for (i = 0; i < 3; i++)
    {
        protect_other(page, PAGE_EXECUTE_READ);
        run_other(page, value);
        protect_other(page, between[i]);
        protect_other(page, PAGE_EXECUTE_READWRITE);
        check_own_rewrite(__LINE__, page, &value);
    }

    /* the header of the work comes after that of the free entries, and counts the changes of the list */
    open_list(other.process, &section, &list);
    if (!list) FAIL("the other program has no work list");
    order_other(ORDER_PROTECT, page, 0x1000, PAGE_EXECUTE_READ);
    run_other(page, value);
    before = ((volatile UINT *)list)[3];
    order_other(ORDER_CALLS, page, 0, 0);
    if (((volatile UINT *)list)[3] != before)
        FAIL("the calls of the other program on itself changed its work list %u times", ((volatile UINT *)list)[3] - before);
    UnmapViewOfFile(list);
    CloseHandle(section);
    end_other();
}

static void other_exec_x86(void)
{
    exec_x86("i686");
}

static void other_exec_x64(void)
{
    exec_x86("x86_64");
}

/* a section of a file with the code that no handle and no other mapping can write. FEX checks the code of others. */
static HANDLE create_code_section(int value)
{
    char dir[MAX_PATH], name[MAX_PATH];
    HANDLE file, section = NULL;
    BYTE page[0x1000];
    DWORD done;

    memset(page, 0xcc, sizeof(page));
    put_x86_code(page, value);
    if (!GetTempPathA(sizeof(dir), dir) || !GetTempFileNameA(dir, "cod", 0, name)) FAIL("no name: error %lu", GetLastError());
    file = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE || !WriteFile(file, page, sizeof(page), &done, NULL))
        FAIL("the file %s: error %lu", name, GetLastError());
    CloseHandle(file);
    file = CreateFileA(name, GENERIC_READ | GENERIC_EXECUTE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE || !(section = CreateFileMappingA(file, NULL, PAGE_EXECUTE_READ, 0, 0, NULL)))
        FAIL("the section of %s: error %lu", name, GetLastError());
    CloseHandle(file);
    return section;
}

/* NtMapViewOfSectionEx() and NtUnmapViewOfSectionEx() on the other process */
static void map_other(HANDLE section, BYTE *addr, DWORD type, DWORD prot)
{
    LONG (WINAPI *map)(HANDLE, HANDLE, void **, const LARGE_INTEGER *, SIZE_T *, ULONG, ULONG, void *, ULONG) =
        ntdll_proc("NtMapViewOfSectionEx");
    void *view = addr;
    SIZE_T size = 0x1000;
    LONG status = map(section, other.process, &view, NULL, &size, type, prot, NULL, 0);

    if (status || view != addr) FAIL("NtMapViewOfSectionEx at %p: status %#lx, %p", addr, status, view);
}

static void unmap_other(BYTE *addr, DWORD flags)
{
    LONG (WINAPI *unmap)(HANDLE, void *, ULONG) = ntdll_proc("NtUnmapViewOfSectionEx");
    LONG status = unmap(other.process, addr, flags);

    if (status) FAIL("NtUnmapViewOfSectionEx at %p: status %#lx", addr, status);
}

static void alloc_other_at(BYTE *addr, DWORD type, DWORD prot)
{
    if (VirtualAllocEx(other.process, addr, 0x1000, type, prot) != addr)
        FAIL("VirtualAllocEx with %#lx at %p: error %lu", type, addr, GetLastError());
}

/* a free address in the other process. Wine and FEX allocate there while its program waits, and get the lowest one that
 * is large enough, so it is far from the start of the free range. */
static BYTE *free_place(void)
{
    BYTE *range = alloc_other(16 << 20, 0, PAGE_NOACCESS);

    if (!VirtualFreeEx(other.process, range, 0, MEM_RELEASE)) FAIL("VirtualFreeEx: error %lu", GetLastError());
    return range + (8 << 20);
}

/* what is at the address of the view after it was unmapped */
enum unmap_round { NEW_VIEW, NEW_VIEW_OWN, NEW_ALLOC, NEW_ALLOC_OWN, NEW_COMMIT, NEW_VIEW_AFTER_WRITE, NEW_TWO_VIEWS,
                   NEW_PLACEHOLDER_VIEW, UNMAP_ROUNDS };

static void unmap_round(const char *arch, enum unmap_round round)
{
    void *(WINAPI *alloc2)(HANDLE, void *, SIZE_T, ULONG, ULONG, void *, ULONG) =
        (void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "VirtualAlloc2");
    HANDLE old = create_code_section(101), new = create_code_section(102), section;
    BYTE *page, *second = NULL;
    BOOL placeholder = round == NEW_PLACEHOLDER_VIEW;
    int value = 0;

    start_x86(arch);
    page = free_place();
    if (placeholder && alloc2(other.process, page, 0x1000, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, NULL, 0) != page)
        FAIL("VirtualAlloc2: error %lu", GetLastError());
    map_other(old, page, placeholder ? MEM_REPLACE_PLACEHOLDER : 0,
              round == NEW_VIEW_AFTER_WRITE ? PAGE_EXECUTE_WRITECOPY : PAGE_EXECUTE_READ);
    run_other(page, 101);
    if (round == NEW_VIEW_AFTER_WRITE) check_own_rewrite(__LINE__, page, &value);
    if (round == NEW_TWO_VIEWS)
    {
        second = free_place() + 0x10000;
        map_other(old, second, 0, PAGE_EXECUTE_READ);
        run_other(second, 101);
    }
    unmap_other(page, placeholder ? MEM_PRESERVE_PLACEHOLDER : 0);
    if (second) unmap_other(second, 0);

    switch (round)
    {
    case NEW_VIEW_OWN:
        if (!DuplicateHandle(GetCurrentProcess(), new, other.process, &section, 0, FALSE, DUPLICATE_SAME_ACCESS))
            FAIL("DuplicateHandle: error %lu", GetLastError());
        other.order->section = section;
        order_other(ORDER_MAP, page, 0, 0);
        break;
    case NEW_ALLOC:
        alloc_other_at(page, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        break;
    case NEW_ALLOC_OWN:
        order_other(ORDER_ALLOC, page, 0x1000, PAGE_EXECUTE_READWRITE);
        break;
    case NEW_COMMIT:
        alloc_other_at(page, MEM_RESERVE, PAGE_NOACCESS);
        alloc_other_at(page, MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        break;
    default:
        map_other(new, page, placeholder ? MEM_REPLACE_PLACEHOLDER : 0, PAGE_EXECUTE_READ);
        if (second) map_other(new, second, 0, PAGE_EXECUTE_READ);
        break;
    }
    if (round == NEW_ALLOC || round == NEW_ALLOC_OWN || round == NEW_COMMIT) check_own_rewrite(__LINE__, page, &value);
    else run_other(page, 102);
    if (second) run_other(second, 102);
    end_other();
    CloseHandle(old);
    CloseHandle(new);
}

static void unmap_x86(const char *arch)
{
    int i;

    for (i = 0; i < UNMAP_ROUNDS; i++) unmap_round(arch, i);
}

static void other_unmap_x86(void)
{
    unmap_x86("i686");
}

static void other_unmap_x64(void)
{
    unmap_x86("x86_64");
}

/* more changes than the work list has entries, while the other program waits */
static void fill_work_list(BYTE *page)
{
    int i;

    for (i = 0; i < 500; i++) protect_other(page, PAGE_EXECUTE_READ);
}

static void full_x86(const char *arch)
{
    int i;

    for (i = 0; i < 3; i++)
    {
        BYTE *page = start_x86(arch), *trapped = alloc_other(0x1000, 0, PAGE_EXECUTE_READWRITE);
        int value = 0, trapped_value = 0;

        /* the write trap of this page is there all the time */
        check_own_rewrite(__LINE__, trapped, &trapped_value);
        if (i) check_own_rewrite(__LINE__, page, &value);
        else write_x86_code(page, ++value);
        protect_other(page, PAGE_EXECUTE_READ);
        run_other(page, value);
        fill_work_list(page);
        protect_other(page, PAGE_EXECUTE_READWRITE);
        if (i < 2) run_other(page, value);
        check_own_rewrite(__LINE__, page, &value);
        check_own_rewrite(__LINE__, trapped, &trapped_value);
        end_other();
    }
}

static void other_full_x86(void)
{
    full_x86("i686");
}

static void other_full_x64(void)
{
    full_x86("x86_64");
}
#endif

static void own_watch(void)
{
    static const DWORD prots[] = { PAGE_READWRITE, PAGE_EXECUTE_READWRITE };
    HANDLE process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, GetCurrentProcessId()), handles[2];
    void *pages[WATCH_PAGES];
    ULONG_PTR count;
    ULONG page_size;
    BYTE *base, data[16];
    DWORD old;
    int i, j;

    if (!process) FAIL("OpenProcess: error %lu", GetLastError());
    other.process = NULL;
    memset(data, 0x5a, sizeof(data));
    handles[0] = GetCurrentProcess();
    handles[1] = process;
    for (i = 0; i < 2; i++)
    {
        base = VirtualAlloc(NULL, WATCH_PAGES * 0x1000, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, prots[i]);
        if (!base) FAIL("VirtualAlloc: error %lu", GetLastError());
        if (!VirtualProtect(base + 0x4000, 0x1000, PAGE_READONLY, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
        for (j = 0; j < 2; j++)
        {
            if (ResetWriteWatch(base, WATCH_PAGES * 0x1000)) FAIL("ResetWriteWatch: error %lu", GetLastError());
            check_write(__LINE__, handles[j], base + 0x1ff8, data, sizeof(data), 0, sizeof(data));
            check_write(__LINE__, handles[j], base + 0x3ff8, data, sizeof(data), STATUS_PARTIAL_COPY_, 8);
            count = WATCH_PAGES;
            if (GetWriteWatch(0, base, WATCH_PAGES * 0x1000, pages, &count, &page_size))
                FAIL("GetWriteWatch: error %lu", GetLastError());
            check_watch(__LINE__, base, pages, count, 0x0e);
        }
        VirtualFree(base, 0, MEM_RELEASE);
    }
    CloseHandle(process);
}

/* The bad- cases: results on a page that can be read but not written, and memory for the calls */
static struct bad_results
{
    void *addr;
    SIZE_T size;
    ULONG_PTR count;
    ULONG granularity;
} *bad;
static BYTE *bad_mem;
static HANDLE alloc_go, alloc_ready;

/* MANAGE_WRITES_TO_EXECUTABLE_MEMORY */
struct manage_writes
{
    ULONG version : 8;
    ULONG enable : 1;
    ULONG allow : 1;
    ULONG spare : 22;
    void *signal;
};

#ifndef __i386__
/* An x86 emulator writes the code it compiles on the thread that runs it. Where that memory is not
 * exempt from the write exceptions, only this keeps such a write from raising one. */
static void allow_exec_writes(void)
{
    LONG (WINAPI *set_thread)(HANDLE, int, void *, ULONG) = ntdll_proc("NtSetInformationThread");
    struct manage_writes manage = { .version = 2, .allow = 1 };
    LONG status;

    if ((status = set_thread(GetCurrentThread(), 48 /* ThreadManageWritesToExecutableMemory */, &manage,
                             sizeof(manage))))
        FAIL("NtSetInformationThread: status %#lx", status);
}
#endif

static DWORD WINAPI alloc_thread(void *arg)
{
#ifndef __i386__
    allow_exec_writes();
#endif
    SetEvent(alloc_ready);
    WaitForSingleObject(alloc_go, INFINITE);
    return VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != NULL;
}

static void bad_protect(DWORD prot)
{
    DWORD old;

    if (!VirtualProtect(bad, 0x1000, prot, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
}

static HANDLE bad_start(void)
{
    HANDLE thread;

    bad = VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    bad_mem = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    if (!bad || !bad_mem) FAIL("VirtualAlloc: error %lu", GetLastError());
    bad_mem[0] = 1;
    bad->addr = bad_mem;
    bad->size = 0;
    bad->count = 4;
    if (!(alloc_go = CreateEventA(NULL, FALSE, FALSE, NULL))) FAIL("CreateEvent: error %lu", GetLastError());
    if (!(alloc_ready = CreateEventA(NULL, FALSE, FALSE, NULL))) FAIL("CreateEvent: error %lu", GetLastError());
    if (!(thread = CreateThread(NULL, 0, alloc_thread, NULL, 0, NULL))) FAIL("CreateThread: error %lu", GetLastError());
    WaitForSingleObject(alloc_ready, INFINITE);
    return thread;
}

static void bad_end(HANDLE thread, LONG status)
{
    DWORD ret = 0;

    SetEvent(alloc_go);
    if (WaitForSingleObject(thread, ALLOC_MS)) FAIL("status %#lx, and VirtualAlloc on another thread hangs", status);
    GetExitCodeThread(thread, &ret);
    if (!ret) FAIL("VirtualAlloc on another thread failed");
    if (status != STATUS_ACCESS_VIOLATION_) FAIL("status %#lx, wanted %#lx", status, STATUS_ACCESS_VIOLATION_);
    CloseHandle(thread);
    CloseHandle(alloc_ready);
    CloseHandle(alloc_go);
}

typedef LONG (WINAPI *watch_fn)(HANDLE, ULONG, void *, SIZE_T, void **, ULONG_PTR *, ULONG *);

static void bad_watch_granularity(void)
{
    HANDLE thread = bad_start();
    watch_fn watch = ntdll_proc("NtGetWriteWatch");
    ULONG_PTR count = 4;
    void *pages[4];

    bad_protect(PAGE_READONLY);
    bad_end(thread, watch(GetCurrentProcess(), 0, bad_mem, 0x10000, pages, &count, &bad->granularity));
}

#ifndef __i386__
static void bad_watch_count(void)
{
    HANDLE thread = bad_start();
    watch_fn watch = ntdll_proc("NtGetWriteWatch");
    ULONG granularity;
    void *pages[4];

    bad_protect(PAGE_READONLY);
    bad_end(thread, watch(GetCurrentProcess(), 0, bad_mem, 0x10000, pages, &bad->count, &granularity));
}

static void bad_watch_pages(void)
{
    HANDLE thread = bad_start();
    watch_fn watch = ntdll_proc("NtGetWriteWatch");
    ULONG_PTR count = 4;
    ULONG granularity;

    bad_protect(PAGE_READONLY);
    bad_end(thread, watch(GetCurrentProcess(), WRITE_WATCH_FLAG_RESET, bad_mem, 0x10000, &bad->addr, &count,
                          &granularity));
}

static void bad_free(void)
{
    LONG (WINAPI *free_nt)(HANDLE, void **, SIZE_T *, ULONG) = ntdll_proc("NtFreeVirtualMemory");
    HANDLE thread = bad_start();

    bad_protect(PAGE_READONLY);
    bad_end(thread, free_nt(GetCurrentProcess(), &bad->addr, &bad->size, MEM_RELEASE));
}

static void bad_flush(void)
{
    LONG (WINAPI *flush)(HANDLE, void **, SIZE_T *, void *) = ntdll_proc("NtFlushVirtualMemory");
    HANDLE thread = bad_start();

    bad_protect(PAGE_READONLY);
    bad_end(thread, flush(GetCurrentProcess(), &bad->addr, &bad->size, NULL));
}

static void bad_map_section(DWORD type)
{
    LONG (WINAPI *map)(HANDLE, HANDLE, void **, ULONG_PTR, SIZE_T, const LARGE_INTEGER *, SIZE_T *, ULONG, ULONG,
                       ULONG) = ntdll_proc("NtMapViewOfSection");
    HANDLE thread = bad_start(), file, section;
    char exe[MAX_PATH];

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    file = CreateFileA(exe, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile %s: error %lu", exe, GetLastError());
    if (!(section = CreateFileMappingA(file, NULL, PAGE_READONLY | type, 0, 0, NULL)))
        FAIL("CreateFileMapping: error %lu", GetLastError());
    bad->addr = NULL;
    bad_protect(PAGE_READONLY);
    bad_end(thread, map(section, GetCurrentProcess(), &bad->addr, 0, 0, NULL, &bad->size, 1, 0, PAGE_READONLY));
    CloseHandle(section);
    CloseHandle(file);
}

static void bad_map(void)
{
    bad_map_section(0);
}

static void bad_map_image(void)
{
    bad_map_section(SEC_IMAGE);
}

static void bad_query_class(int class, SIZE_T size)
{
    LONG (WINAPI *query)(HANDLE, const void *, int, void *, SIZE_T, SIZE_T *) = ntdll_proc("NtQueryVirtualMemory");
    HANDLE thread = bad_start();

    bad_protect(PAGE_READONLY);
    bad_end(thread, query(GetCurrentProcess(), bad_mem, class, bad, size, NULL));
}

static void bad_query(void)
{
    bad_query_class(0 /* MemoryBasicInformation */, sizeof(MEMORY_BASIC_INFORMATION));
}

static void bad_region(void)
{
    /* the size of MEMORY_REGION_INFORMATION */
    bad_query_class(3 /* MemoryRegionInformation */, 48);
}

/* MEMORY_WORKING_SET_EX_INFORMATION */
struct set_entry
{
    BYTE *addr;
    ULONG_PTR attributes;
};

/* makes an entry read-only once the call has cleared it */
static DWORD WINAPI protect_entry(void *arg)
{
    struct set_entry *entry = arg;
    DWORD old;

    while (*(volatile ULONG_PTR *)&entry->attributes) YieldProcessor();
    return VirtualProtect(entry, sizeof(*entry), PAGE_READONLY, &old);
}

static void bad_working_set(void)
{
    LONG (WINAPI *query)(HANDLE, const void *, int, void *, SIZE_T, SIZE_T *) = ntdll_proc("NtQueryVirtualMemory");
    SIZE_T size = SET_ENTRIES * sizeof(struct set_entry);
    struct set_entry *set = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    BYTE *pages = VirtualAlloc(NULL, SET_PAGES * 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    HANDLE thread = bad_start(), protect;
    LONG status = 0;
    DWORD old;
    int i, round;

    if (!set || !pages) FAIL("VirtualAlloc: error %lu", GetLastError());
    for (i = 0; i < SET_ENTRIES; i++) set[i].addr = pages + (i * 40503u % SET_PAGES) * 0x1000;
    for (round = 0; !status && round < SET_ROUNDS; round++)
    {
        if (!VirtualProtect(set, size, PAGE_READWRITE, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
        set[SET_ENTRIES - 1].attributes = 1;
        if (!(protect = CreateThread(NULL, 0, protect_entry, &set[SET_ENTRIES - 1], 0, NULL)))
            FAIL("CreateThread: error %lu", GetLastError());
        status = query(GetCurrentProcess(), NULL, 4 /* MemoryWorkingSetExInformation */, set, size, NULL);
        WaitForSingleObject(protect, INFINITE);
        CloseHandle(protect);
    }
    bad_end(thread, status);
}

/* The call only works while writes to executable memory raise exceptions, so both threads are allowed
 * such writes before they are turned on */
static void bad_dirty(void)
{
    LONG (WINAPI *set_memory)(HANDLE, int, ULONG_PTR, void *, void *, ULONG) = ntdll_proc("NtSetInformationVirtualMemory");
    LONG (WINAPI *set_process)(HANDLE, int, void *, ULONG) = ntdll_proc("NtSetInformationProcess");
    HANDLE thread = bad_start();
    struct manage_writes manage = { .version = 2, .enable = 1 };
    LONG status, ret;
    ULONG zero = 0;

    bad_protect(PAGE_NOACCESS);
    allow_exec_writes();
    if ((status = set_process(GetCurrentProcess(), 83 /* ProcessManageWritesToExecutableMemory */, &manage, sizeof(manage))))
        FAIL("NtSetInformationProcess: status %#lx", status);
    status = set_memory(GetCurrentProcess(), 3 /* VmPageDirtyStateInformation */, 1, bad, &zero, sizeof(zero));
    manage.enable = 0;
    /* takes the same lock, so not before the check */
    bad_end(thread, status);
    if ((ret = set_process(GetCurrentProcess(), 83, &manage, sizeof(manage))))
        FAIL("NtSetInformationProcess to turn it off: status %#lx", ret);
}
#endif

static LONG CALLBACK exception_stack_handler(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode != (DWORD)STATUS_ACCESS_VIOLATION_ &&
        ep->ExceptionRecord->ExceptionCode != (DWORD)STATUS_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    TerminateProcess(GetCurrentProcess(), CHILD_HANDLED);
    return EXCEPTION_CONTINUE_SEARCH;
}

static void __attribute__((noreturn)) fault_with_stack(char *sp)
{
#if defined(__aarch64__) && !defined(__arm64ec__)
    asm volatile("mov sp, %0\n\tstr wzr, [%1]" :: "r"(sp), "r"((ULONG_PTR)8));
#elif defined(__i386__)
    asm volatile("movl %0, %%esp\n\tmovl $0, (%1)" :: "r"(sp), "r"((ULONG_PTR)8));
#else
    asm volatile("movq %0, %%rsp\n\tmovl $0, (%1)" :: "r"(sp), "r"((ULONG_PTR)8));
#endif
    __builtin_unreachable();
}

#ifdef __x86_64__
static void handled(void)
{
    TerminateProcess(GetCurrentProcess(), CHILD_HANDLED);
}
#endif

/* For x64 code ntdll writes a context to the stack when a system call continues it. An exception gets there only
 * when its frame can't be written. */
static void __attribute__((noreturn)) use_stack(char *sp)
{
#ifdef __x86_64__
    CONTEXT context;

    RtlCaptureContext(&context);
    context.Rsp = (ULONG_PTR)sp - 8;
    context.Rip = (ULONG_PTR)handled;
    RtlRestoreContext(&context, NULL);
    __builtin_unreachable();
#else
    fault_with_stack(sp);
#endif
}

/* as in an overflow: the stack pointer is in the guard page */
static DWORD CALLBACK last_guard_thread(void *arg)
{
    use_stack((char *)((NT_TIB *)NtCurrentTeb())->StackLimit - 0x100);
}

/* as after an overflow: the stack is writable, except for its last page, which the frame reaches */
static DWORD CALLBACK last_page_thread(void *arg)
{
    char *stack = *(char **)((char *)NtCurrentTeb() + TEB_DEALLOCATION_STACK);
    char *limit = ((NT_TIB *)NtCurrentTeb())->StackLimit;

    if (!VirtualAlloc(stack + 0x1000, limit - stack - 0x1000, MEM_COMMIT, PAGE_READWRITE)) TerminateProcess(GetCurrentProcess(), 2);
    use_stack(stack + 0x1200);
}

/* as a coroutine library does: a stack without a guard page, committed down to its base */
static DWORD CALLBACK own_stack_thread(void *arg)
{
    char *stack = VirtualAlloc(NULL, 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();

    if (!stack) TerminateProcess(GetCurrentProcess(), 2);
    tib->StackBase = stack + 0x40000;
    tib->StackLimit = stack;
    *(char **)((char *)tib + TEB_DEALLOCATION_STACK) = stack;
    use_stack(stack + 0x1200);
}

/* i686 programs recovered with smaller frames before, 64-bit ones with none */
#ifdef __i386__
#define OVERFLOW_FRAME 3056
#else
#define OVERFLOW_FRAME 1040
#endif

static __attribute__((noinline)) int recurse(int n)
{
    volatile char buf[OVERFLOW_FRAME];
    unsigned int i;

    if (n < 0) return 0;
    for (i = 0; i < sizeof(buf); i += 64) buf[i] = n;
    return recurse(n + 1) + buf[n % sizeof(buf)];
}

/* __try { recurse(0); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return GetExceptionCode(); } */
#ifdef __i386__
static __attribute__((used)) EXCEPTION_DISPOSITION __cdecl guarded_handler(EXCEPTION_RECORD *rec, void *frame, CONTEXT *context,
                                                                          void *dispatch)
{
    if (rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) return ExceptionContinueSearch;
    RtlUnwind(frame, NULL, rec, 0);
    asm volatile("movl %0, %%esp\n\tjmp *8(%%esp)" :: "r"(frame), "a"(rec->ExceptionCode));
    __builtin_unreachable();
}

static __attribute__((naked, noinline)) DWORD guarded_recurse(int (*func)(int))
{
    asm("pushl %ebp\n\t"
        "movl %esp, %ebp\n\t"
        "pushl %ebx\n\t"
        "pushl %esi\n\t"
        "pushl %edi\n\t"
        "pushl $1f\n\t"
        "pushl $_guarded_handler\n\t"
        "pushl %fs:0\n\t"
        "movl %esp, %fs:0\n\t"
        "pushl $0\n\t"
        "calll *8(%ebp)\n\t"
        "addl $4, %esp\n\t"
        "xorl %eax, %eax\n"
        "1:\tpopl %fs:0\n\t"
        "addl $8, %esp\n\t"
        "popl %edi\n\t"
        "popl %esi\n\t"
        "popl %ebx\n\t"
        "popl %ebp\n\t"
        "retl");
}
#elif defined(__x86_64__)
static __attribute__((naked, noinline)) DWORD guarded_recurse(int (*func)(int))
{
    asm(".seh_proc guarded_recurse\n\t"
        "subq $40, %rsp\n\t"
        ".seh_stackalloc 40\n\t"
        ".seh_endprologue\n\t"
        ".seh_handler __C_specific_handler, @except\n\t"
        "movq %rcx, %rax\n\t"
        "xorl %ecx, %ecx\n"
        ".Lguarded_begin:\tcallq *%rax\n\t"
        "nop\n"
        ".Lguarded_end:\txorl %eax, %eax\n"
        ".Lguarded_except:\taddq $40, %rsp\n\t"
        "retq\n\t"
        ".seh_handlerdata\n\t"
        ".long 1\n\t"
        ".rva .Lguarded_begin, .Lguarded_end\n\t"
        ".long 1\n\t" /* EXCEPTION_EXECUTE_HANDLER */
        ".rva .Lguarded_except\n\t"
        ".text\n\t"
        ".seh_endproc");
}
#else
static __attribute__((naked, noinline)) DWORD guarded_recurse(int (*func)(int))
{
    asm(".seh_proc guarded_recurse\n\t"
        "stp x29, x30, [sp, #-16]!\n\t"
        ".seh_save_fplr_x 16\n\t"
        "mov x29, sp\n\t"
        ".seh_set_fp\n\t"
        ".seh_endprologue\n\t"
        ".seh_handler __C_specific_handler, @except\n\t"
        "mov x8, x0\n\t"
        "mov w0, #0\n"
        ".Lguarded_begin:\tblr x8\n\t"
        "nop\n"
        ".Lguarded_end:\tmov w0, #0\n"
        ".Lguarded_except:\n\t"
        ".seh_startepilogue\n\t"
        "ldp x29, x30, [sp], #16\n\t"
        ".seh_save_fplr_x 16\n\t"
        ".seh_endepilogue\n\t"
        "ret\n\t"
        ".seh_handlerdata\n\t"
        ".long 1\n\t"
        ".rva .Lguarded_begin, .Lguarded_end\n\t"
        ".long 1\n\t" /* EXCEPTION_EXECUTE_HANDLER */
        ".rva .Lguarded_except\n\t"
        ".text\n\t"
        ".seh_endproc");
}
#endif

static void *main_fiber;
static DWORD overflow_result;

static DWORD CALLBACK overflow_twice(void *arg)
{
    DWORD first = guarded_recurse(recurse);

    if (first != (DWORD)STATUS_STACK_OVERFLOW) return overflow_result = 50;
    if (!_resetstkoflw()) return overflow_result = 51;
    if (guarded_recurse(recurse) != (DWORD)STATUS_STACK_OVERFLOW) return overflow_result = 52;
    return overflow_result = CHILD_HANDLED;
}

/* one page at most with the rest of its frame */
static __attribute__((noinline)) int recurse_large(int n)
{
    volatile char buf[3900];
    unsigned int i;

    if (n < 0) return 0;
    for (i = 0; i < sizeof(buf); i += 64) buf[i] = n;
    return recurse_large(n + 1) + buf[n % sizeof(buf)];
}

static ULONG_PTR overflow_left;

static LONG CALLBACK overflow_left_handler(EXCEPTION_POINTERS *ep)
{
#ifdef __i386__
    ULONG_PTR sp = ep->ContextRecord->Esp;
#elif defined(__x86_64__)
    ULONG_PTR sp = ep->ContextRecord->Rsp;
#else
    ULONG_PTR sp = ep->ContextRecord->Sp;
#endif

    if (ep->ExceptionRecord->ExceptionCode == (DWORD)STATUS_STACK_OVERFLOW)
        overflow_left = sp - *(ULONG_PTR *)((char *)NtCurrentTeb() + TEB_DEALLOCATION_STACK);
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD CALLBACK overflow_guarantee(void *arg)
{
    const ULONG guarantee = 0x10000;
    ULONG size = guarantee;
    unsigned int i;

    AddVectoredExceptionHandler(1, overflow_left_handler);
    if (!SetThreadStackGuarantee(&size)) return overflow_result = 53;
    for (i = 0; i < 2; i++)
    {
        overflow_left = 0;
        if (guarded_recurse(recurse_large) != (DWORD)STATUS_STACK_OVERFLOW) return overflow_result = 54;
        /* the stack pointer can be a little below the address that faults */
        if (overflow_left + 0x100 < guarantee) return overflow_result = 55;
        if (!_resetstkoflw()) return overflow_result = 56;
    }
    return overflow_result = CHILD_HANDLED;
}

static void CALLBACK overflow_fiber(void *arg)
{
    overflow_twice(arg);
    SwitchToFiber(main_fiber);
}

static char *small_stack;

static LONG CALLBACK overflow_end_handler(EXCEPTION_POINTERS *ep)
{
    MEMORY_BASIC_INFORMATION info;

    if (ep->ExceptionRecord->ExceptionCode != (DWORD)STATUS_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    if (!VirtualQuery(small_stack + 0x2000, &info, sizeof(info))) TerminateProcess(GetCurrentProcess(), 2);
    TerminateProcess(GetCurrentProcess(), info.Protect == PAGE_READONLY ? CHILD_HANDLED : CHILD_LOST);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* in the process of its own, the result is CHILD_HANDLED */
static int stack_overflow_main(const char *kind)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    HANDLE thread;
    void *fiber;
    DWORD old;

    if (!strcmp(kind, "main")) return overflow_twice(NULL);
    if (!strcmp(kind, "thread") || !strcmp(kind, "guarantee"))
    {
        overflow_result = CHILD_LOST;
        if (!(thread = CreateThread(NULL, 0, *kind == 't' ? overflow_twice : overflow_guarantee, NULL, 0, NULL))) return 2;
        WaitForSingleObject(thread, INFINITE);
        return overflow_result;
    }
    if (!strcmp(kind, "fiber"))
    {
        if (!(main_fiber = ConvertThreadToFiber(NULL)) || !(fiber = CreateFiber(0, overflow_fiber, NULL))) return 2;
        SwitchToFiber(fiber);
        return overflow_result;
    }
    /* two pages, the upper one is the guard page, and one that is not part of the stack */
    small_stack = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!small_stack || !VirtualProtect(small_stack + 0x1000, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old) ||
        !VirtualProtect(small_stack + 0x2000, 0x1000, PAGE_READONLY, &old)) return 2;
    AddVectoredExceptionHandler(1, overflow_end_handler);
    *(char **)((char *)tib + TEB_DEALLOCATION_STACK) = small_stack;
    tib->StackLimit = tib->StackBase = small_stack + 0x2000;
    *(volatile char *)(small_stack + 0x1800) = 0;
    return CHILD_LOST;
}

/* in the process of its own: fault with less than the size of a frame left above the page */
static __attribute__((noinline)) int exception_stack_main(const char *kind)
{
    char *page = (char *)(((ULONG_PTR)__builtin_frame_address(0) - 0x40000) & ~(ULONG_PTR)0xffff), *sp = page + 0x4200;
    volatile char *p;
    DWORD old;
    BOOL ret = TRUE;

    if (!strncmp(kind, "overflow-", 9)) return stack_overflow_main(kind + 9);
    AddVectoredExceptionHandler(1, exception_stack_handler);
    if (!strncmp(kind, "last-", 5) || !strcmp(kind, "own-stack"))
    {
        HANDLE thread = CreateThread(NULL, 0, *kind == 'o' ? own_stack_thread :
                                     strcmp(kind, "last-guard") ? last_page_thread : last_guard_thread, NULL, 0, NULL);

        if (!thread) return 2;
        WaitForSingleObject(thread, INFINITE);
        return CHILD_LOST;
    }
    for (p = (char *)__builtin_frame_address(0) - 0x1000; p > page - 0x20000; p -= 0x1000) *p = 0;
    if (!strcmp(kind, "decommitted")) ret = VirtualFree(page, 0x4000, MEM_DECOMMIT);
    else if (!strncmp(kind, "guard", 5))
    {
        /* a stack that is committed down to the guard page and reserved below it */
        ret = VirtualFree(page - 0x20000, 0x20000, MEM_DECOMMIT) &&
              VirtualProtect(page, 0x4000, PAGE_READWRITE | PAGE_GUARD, &old);
        ((NT_TIB *)NtCurrentTeb())->StackLimit = page + 0x4000;
        sp = page + (strcmp(kind, "guard-low") ? 0x3f00 : 0x200);
    }
    else if (!strcmp(kind, "unmapped")) sp = (char *)0x8000;
    else if (!strcmp(kind, "zero")) sp = NULL;
#if defined(__aarch64__) && !defined(__arm64ec__)
    else if (!strcmp(kind, "code"))
    {
        if (!VirtualProtect(page, 0x4000, PAGE_EXECUTE_READWRITE, &old)) return 2;
        *(DWORD *)page = 0xd65f03c0; /* ret */
        FlushInstructionCache(GetCurrentProcess(), page, 4);
        ((void (*)(void))page)();
    }
#else
    else if (!strcmp(kind, "code"))
    {
        void (WINAPI *fill)(void *, SIZE_T, BYTE) = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlFillMemory");
        void *readonly = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
#ifdef __x86_64__
        register ULONG_PTR r8 asm("r8") = 0;
#endif

        if (!fill || !readonly || !VirtualProtect(page, 0x4000, PAGE_EXECUTE_READWRITE, &old)) return 2;
        /* the emulator protects the 4K pages that ran code, the frame is in the last one */
        for (p = page; p < page + 0x4000; p += 0x1000) *p = (char)0xc3; /* ret */
        for (p = page; p < page + 0x4000; p += 0x1000) ((void (*)(void))p)();
#ifdef __x86_64__
        /* the function is native, so its exception has the frame on this stack */
        asm volatile("movq %0, %%rsp\n\tcall *%1" :: "r"(page + 0x4300), "r"(fill), "c"(readonly), "d"((SIZE_T)16), "r"(r8));
#endif
    }
#endif
#if defined(__aarch64__) && !defined(__arm64ec__)
    else if (!strcmp(kind, "watched"))
    {
        page = VirtualAlloc(NULL, 0x40000, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
        if (!page) return 2;
        sp = page + 0x20200;
    }
#endif
    else ret = VirtualProtect(page, 0x4000, strcmp(kind, "readonly") ? PAGE_NOACCESS : PAGE_READONLY, &old);
    if (!ret) return 2;
    fault_with_stack(sp);
}

struct stack_kind
{
    const char *name;
    DWORD want;
};

static void run_stack_kinds(const struct stack_kind *kinds, unsigned int count)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 64];
    unsigned int i;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    for (i = 0; i < count; i++)
    {
        STARTUPINFOA si = { sizeof(si) };
        PROCESS_INFORMATION pi;
        DWORD ret = 0;

        snprintf(cmd, sizeof(cmd), "ntdll " EXCEPTION_STACK_ARG " %s", kinds[i].name);
        if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            FAIL("CreateProcess: error %lu", GetLastError());
        if (WaitForSingleObject(pi.hProcess, CHILD_MS))
        {
            TerminateProcess(pi.hProcess, 1);
            FAIL("the process hangs, %s", kinds[i].name);
        }
        GetExitCodeProcess(pi.hProcess, &ret);
        if (ret != kinds[i].want) FAIL("the process ended with %#lx, wanted %#lx, %s", ret, kinds[i].want, kinds[i].name);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static void exception_stack(void)
{
    static const struct stack_kind kinds[] =
    {
        { "readonly", STATUS_ACCESS_VIOLATION_ }, { "noaccess", STATUS_ACCESS_VIOLATION_ },
        { "decommitted", STATUS_ACCESS_VIOLATION_ }, { "unmapped", STATUS_ACCESS_VIOLATION_ },
        { "zero", STATUS_ACCESS_VIOLATION_ }, { "guard", CHILD_HANDLED },
        { "guard-low", CHILD_HANDLED }, { "code", CHILD_HANDLED }, { "own-stack", CHILD_HANDLED },
        { "last-guard", CHILD_HANDLED }, { "last-page", CHILD_LOST },
#if defined(__aarch64__) && !defined(__arm64ec__)
        { "watched", CHILD_HANDLED },
#endif
    };

    run_stack_kinds(kinds, sizeof(kinds) / sizeof(kinds[0]));
}

static void stack_overflow(void)
{
    static const struct stack_kind kinds[] =
    {
        { "overflow-main", CHILD_HANDLED }, { "overflow-thread", CHILD_HANDLED }, { "overflow-fiber", CHILD_HANDLED },
        { "overflow-end", CHILD_HANDLED }, { "overflow-guarantee", CHILD_HANDLED },
    };

    run_stack_kinds(kinds, sizeof(kinds) / sizeof(kinds[0]));
}

#if defined(__i386__) || defined(__x86_64__)
#define MXCSR_BITS 0xffc0  /* all but the exception flags, which FEX does not keep */
static DWORD mxcsr_seen, mxcsr_next;

static LONG CALLBACK mxcsr_handler(EXCEPTION_POINTERS *ep)
{
    CONTEXT *context = ep->ContextRecord;
#ifdef __i386__
    DWORD *mxcsr = (DWORD *)(context->ExtendedRegisters + 24);
#else
    DWORD *mxcsr = &context->MxCsr;
#endif

    if (ep->ExceptionRecord->ExceptionCode != STATUS_ILLEGAL_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    mxcsr_seen = *mxcsr;
    if (mxcsr_next) *mxcsr = mxcsr_next;
#ifdef __i386__
    context->Eip += 2;
#else
    context->FltSave.MxCsr = *mxcsr;
    context->Rip += 2;
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void mxcsr(void)
{
    static const DWORD values[] = { 0x1f80, 0x3f80, 0x5f80, 0x7f80, 0x9f80, 0x1fc0, 0xffc0 };
    static const DWORD initial = 0x1f80;
    static const WORD fcw_down = 0x77f, fcw_initial = 0x37f;
    void *handler = AddVectoredExceptionHandler(1, mxcsr_handler);
    unsigned int i, j, count = sizeof(values) / sizeof(values[0]);
    DWORD in, out;

    for (i = 0; i < count; i++)
        for (j = 0; j < count; j++)
        {
            in = values[i];
            mxcsr_next = values[j];
            asm volatile("ldmxcsr %1\n\tud2\n\tstmxcsr %0\n\tldmxcsr %2" : "=m"(out) : "m"(in), "m"(initial) : "memory");
            if ((mxcsr_seen ^ in) & MXCSR_BITS) FAIL("%#lx in the handler, wanted %#lx", mxcsr_seen, in);
            if ((out ^ mxcsr_next) & MXCSR_BITS) FAIL("%#lx after the handler set %#lx", out, mxcsr_next);
        }
    mxcsr_next = 0;
    asm volatile("fldcw %1\n\tud2\n\tstmxcsr %0\n\tfldcw %2" : "=m"(out) : "m"(fcw_down), "m"(fcw_initial) : "memory");
    if ((out ^ initial) & MXCSR_BITS) FAIL("%#lx after a fault with another x87 rounding mode, wanted %#lx", out, initial);
    RemoveVectoredExceptionHandler(handler);
}
#endif

#ifndef __x86_64__
static volatile LONG context_done;

static DWORD WINAPI set_bad_context(void *arg)
{
    DWORD error = SetThreadContext(GetCurrentThread(), arg) ? 0 : GetLastError();

    context_done = 1;
    while (context_done != 2) YieldProcessor();
    return error;
}

static DWORD WINAPI read_context(void *thread)
{
    CONTEXT context = { .ContextFlags = CONTEXT_CONTROL };
    BOOL ret;

    if (SuspendThread(thread) == ~0u) return 0;
    ret = GetThreadContext(thread, &context);
    ResumeThread(thread);
    return ret;
}

static void bad_context(void)
{
#ifdef __i386__
    const DWORD flags = CONTEXT_EXTENDED_REGISTERS, readable = offsetof(CONTEXT, ExtendedRegisters[256]);
#else
    const DWORD flags = CONTEXT_FLOATING_POINT, readable = offsetof(CONTEXT, Fpcr);
#endif
    BYTE *pages = VirtualAlloc(NULL, 0x20000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    CONTEXT *context = (CONTEXT *)(pages + 0x10000 - readable);
    HANDLE thread, reader;
    DWORD old, ret = 0;

    if (!pages) FAIL("VirtualAlloc: error %lu", GetLastError());
    context->ContextFlags = flags;
    if (!VirtualProtect(pages + 0x10000, 0x10000, PAGE_NOACCESS, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
    if (!(thread = CreateThread(NULL, 0, set_bad_context, context, 0, NULL))) FAIL("CreateThread: error %lu", GetLastError());
    while (!context_done) Sleep(1);
    if (!(reader = CreateThread(NULL, 0, read_context, thread, 0, NULL))) FAIL("CreateThread: error %lu", GetLastError());
    if (WaitForSingleObject(reader, SUSPEND_MS)) FAIL("the thread can't be suspended after the call");
    GetExitCodeThread(reader, &ret);
    if (!ret) FAIL("GetThreadContext of the thread failed");
    context_done = 2;
    WaitForSingleObject(thread, INFINITE);
    GetExitCodeThread(thread, &ret);
    if (ret != ERROR_NOACCESS) FAIL("SetThreadContext: error %lu, wanted %lu", ret, (DWORD)ERROR_NOACCESS);
    CloseHandle(reader);
    CloseHandle(thread);
    VirtualFree(pages, 0, MEM_RELEASE);
}

#endif

#ifdef __x86_64__
static __attribute__((noinline)) int new_code(int value)
{
    return value * 3 + 1;
}

static void own_code(void)
{
    LONG (WINAPI *set_process)(HANDLE, int, void *, ULONG) = ntdll_proc("NtSetInformationProcess");
    struct manage_writes manage = { .version = 2, .enable = 1 };
    volatile int value = 5;
    LONG status;

    if ((status = set_process(GetCurrentProcess(), 83 /* ProcessManageWritesToExecutableMemory */, &manage, sizeof(manage))))
        FAIL("NtSetInformationProcess: status %#lx", status);
    value = new_code(value);
    manage.enable = 0;
    if ((status = set_process(GetCurrentProcess(), 83, &manage, sizeof(manage))))
        FAIL("NtSetInformationProcess to turn it off: status %#lx", status);
    if (value != 16) FAIL("the new code returned %d", value);
}

static int no_unwind_seen;

static __attribute__((used)) EXCEPTION_DISPOSITION no_unwind_handler(EXCEPTION_RECORD *rec, void *frame, CONTEXT *context, void *dispatch)
{
    if (rec->ExceptionCode != NO_UNWIND_CODE) return ExceptionContinueSearch;
    no_unwind_seen++;
    return ExceptionContinueExecution;
}

/* code(exception, flags, count, args) with r10 = raise, below no_unwind_handler() */
static __attribute__((naked)) void call_no_unwind(DWORD exception, DWORD flags, DWORD count, const ULONG_PTR *args,
                                                  void *code, void *raise)
{
    asm(".seh_proc call_no_unwind\n\t"
        "pushq %rbp\n\t"
        ".seh_pushreg %rbp\n\t"
        "movq %rsp, %rbp\n\t"
        ".seh_setframe %rbp, 0\n\t"
        "subq $32, %rsp\n\t"
        ".seh_stackalloc 32\n\t"
        ".seh_endprologue\n\t"
        ".seh_handler no_unwind_handler, @except\n\t"
        "movq 0x38(%rbp), %r10\n\t"
        "callq *0x30(%rbp)\n\t"
        "nop\n\t" /* what follows would count as the epilogue */
        "addq $32, %rsp\n\t"
        "popq %rbp\n\t"
        "retq\n\t"
        ".seh_endproc");
}

/* The return address is on top of the stack at the call, as the unwinder expects it of code without unwind data. */
static void no_unwind(void)
{
    static const BYTE code[] =
    {
        0xff, 0x34, 0x24, /* pushq (%rsp) */
        0x41, 0xff, 0xd2, /* callq *%r10 */
        0x58,             /* popq %rax */
        0xc3,             /* retq */
    };
    void *page = VirtualAlloc(NULL, sizeof(code), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

    if (!page) FAIL("VirtualAlloc: error %lu", GetLastError());
    memcpy(page, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), page, sizeof(code));
    call_no_unwind(NO_UNWIND_CODE, 0, 0, NULL, page, RaiseException);
    if (no_unwind_seen != 1) FAIL("the handler ran %d times", no_unwind_seen);
    VirtualFree(page, 0, MEM_RELEASE);
}
#endif

#if defined(__aarch64__) && !defined(__arm64ec__)
static void raise_exception(void)
{
    RaiseException(NO_UNWIND_CODE, 0, 0, NULL);
}

static void do_nothing(void)
{
}

/* calls raise_exception() from code that no unwind data covers, or faults there right after a call */
static int no_unwind_main(BOOL fault)
{
    UINT32 code[] =
    {
        0xa9bf7bfd, /* stp x29, x30, [sp, #-16]! */
        0x910003fd, /* mov x29, sp */
        0xd63f0000, /* blr x0 */
        0xa8c17bfd, /* ldp x29, x30, [sp], #16 */
        0xd65f03c0, /* ret */
    };
    void *page = VirtualAlloc(NULL, sizeof(code), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

    if (!page) return 1;
    if (fault) code[3] = 0; /* udf #0 */
    memcpy(page, code, sizeof(code));
    FlushInstructionCache(GetCurrentProcess(), page, sizeof(code));
    ((void (*)(void (*)(void)))page)(fault ? do_nothing : raise_exception);
    return 1;
}

static void no_unwind_process(const char *what, DWORD want)
{
    char exe[MAX_PATH], cmd[64];
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD ret = 0;

    GetModuleFileNameA(NULL, exe, sizeof(exe));
    sprintf(cmd, "ntdll %s %s", NO_UNWIND_ARG, what);
    if (!CreateProcessA(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcess: error %lu", GetLastError());
    if (WaitForSingleObject(pi.hProcess, NO_UNWIND_MS))
    {
        TerminateProcess(pi.hProcess, 1);
        FAIL("the process hangs after its exception, %s", what);
    }
    GetExitCodeProcess(pi.hProcess, &ret);
    if (ret != want) FAIL("the process ended with %#lx, wanted %#lx, %s", ret, want, what);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

static void no_unwind(void)
{
    no_unwind_process("raise", NO_UNWIND_CODE);
    no_unwind_process("fault", STATUS_ILLEGAL_INSTRUCTION);
}
#endif

#ifndef __i386__
static void write_own(HANDLE process, void *addr, const void *data, SIZE_T size)
{
    SIZE_T written = 0;

    if (!WriteProcessMemory(process, addr, data, size, &written))
        FAIL("WriteProcessMemory to %p: error %lu", addr, GetLastError());
    if (written != size) FAIL("WriteProcessMemory to %p wrote %lu of %lu bytes", addr, (ULONG)written, (ULONG)size);
}

static void run_native(void);
static volatile LONG stop_runner;

/* runs native code on the page under test until told to stop */
static DWORD WINAPI runner(void *arg)
{
    while (!stop_runner) run_native();
    return 0;
}

/* READ_ROUNDS ReadFile() calls of the data, which a temporary file holds, into dst, while another
 * thread runs code on dst's page */
static void read_own(void *dst, const void *data, DWORD size)
{
    char dir[MAX_PATH], name[MAX_PATH];
    HANDLE file, thread;
    DWORD done = 0;
    int round;

    if (!GetTempPathA(sizeof(dir), dir) || !GetTempFileNameA(dir, "ntd", 0, name))
        FAIL("temporary file name: error %lu", GetLastError());
    file = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                       FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile %s: error %lu", name, GetLastError());
    if (!WriteFile(file, data, size, &done, NULL) || done != size) FAIL("WriteFile: error %lu", GetLastError());
    stop_runner = 0;
    if (!(thread = CreateThread(NULL, 0, runner, NULL, 0, NULL))) FAIL("CreateThread: error %lu", GetLastError());
    for (round = 1; round <= READ_ROUNDS; round++)
    {
        SetFilePointer(file, 0, NULL, FILE_BEGIN);
        done = 0;
        if (!ReadFile(file, dst, size, &done, NULL))
            FAIL("round %d: ReadFile into %p: error %lu", round, dst, GetLastError());
        if (done != size) FAIL("round %d: ReadFile into %p read %lu of %lu bytes", round, dst, done, size);
        if (memcmp(dst, data, size)) FAIL("round %d: ReadFile into %p: wrong data", round, dst);
    }
    InterlockedExchange(&stop_runner, 1);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    CloseHandle(file);
}

static HANDLE open_own(void)
{
    HANDLE process = OpenProcess(PROCESS_ALL_ACCESS, FALSE, GetCurrentProcessId());

    if (!process) FAIL("OpenProcess: error %lu", GetLastError());
    return process;
}

/* a handle to this process without PROCESS_VM_WRITE may not write, also into a flipped page */
static void write_denied(void *addr, const void *data, SIZE_T size)
{
    HANDLE process = OpenProcess(PROCESS_VM_READ | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE,
                                 GetCurrentProcessId());
    SIZE_T written = 0;

    if (!process) FAIL("OpenProcess: error %lu", GetLastError());
    if (WriteProcessMemory(process, addr, data, size, &written))
        FAIL("WriteProcessMemory to %p through a handle without PROCESS_VM_WRITE succeeded", addr);
    if (GetLastError() != ERROR_ACCESS_DENIED)
        FAIL("WriteProcessMemory to %p through a handle without PROCESS_VM_WRITE: error %lu, wanted %lu", addr,
             GetLastError(), (DWORD)ERROR_ACCESS_DENIED);
    CloseHandle(process);
}
#endif

#if defined(__aarch64__) && !defined(__arm64ec__)
static void run_code(UINT32 *page, int want)
{
    int got = ((int (*)(void))page)();

    if (got != want) FAIL("code at %p returned %d, wanted %d", page, got, want);
}

/* A writable and executable page with code that returns 0, run once, which makes Wine map it
 * executable */
static UINT32 *new_code_page(void)
{
    UINT32 *page = VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

    if (!page) FAIL("VirtualAlloc: error %lu", GetLastError());
    put_code(page, 0);
    FlushInstructionCache(GetCurrentProcess(), page, 8);
    run_code(page, 0);
    return page;
}

static void own_write(void)
{
    UINT32 *page = new_code_page(), code[2];
    int round;

    for (round = 1; round <= WRITE_ROUNDS; round++)
    {
        put_code(code, round);
        write_own(GetCurrentProcess(), page, code, sizeof(code));
        /* runs the new code, which makes Wine map the page executable again */
        run_code(page, round);
    }
    VirtualFree(page, 0, MEM_RELEASE);
}

/* kernelbase flushes the instruction cache through the handle it got, which ntdll's
 * NtFlushInstructionCache() does only for the pseudo handle, so these writes leave the code as
 * it is */
static void own_write_handle(void)
{
    UINT32 *page = new_code_page(), code[2];
    HANDLE process = open_own();
    int round;

    put_code(code, 0);
    for (round = 1; round <= WRITE_ROUNDS; round++)
    {
        write_own(process, page, code, sizeof(code));
        run_code(page, 0);
    }
    write_denied(page, code, sizeof(code));
    CloseHandle(process);
    VirtualFree(page, 0, MEM_RELEASE);
}

static void write_split(int shift)
{
    LONG (WINAPI *pNtWriteVirtualMemory)(HANDLE, void *, const void *, SIZE_T, SIZE_T *) =
        ntdll_proc("NtWriteVirtualMemory");
    BYTE *base = VirtualAlloc(NULL, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE), *dst;
    BYTE want[SPLIT_SIZE];
    SIZE_T written = 0;
    UINT32 *code;
    LONG status;
    int i;

    if (!base) FAIL("VirtualAlloc: error %lu", GetLastError());
    for (i = 0; i < 0x2000; i++) base[i] = (BYTE)(i * 7 + 3);
    /* code in the second page, run once, which makes Wine map that page executable; the first page
     * runs no code and stays writable */
    code = (UINT32 *)(base + 0x1800);
    put_code(code, 0);
    FlushInstructionCache(GetCurrentProcess(), code, 8);
    run_code(code, 0);
    dst = base + 0x1000 - SPLIT_SIZE / 2;
    memcpy(want, dst + shift, SPLIT_SIZE);
    status = pNtWriteVirtualMemory(GetCurrentProcess(), dst, dst + shift, SPLIT_SIZE, &written);
    if (status) FAIL("NtWriteVirtualMemory to %p: status %#lx", dst, status);
    if (written != SPLIT_SIZE) FAIL("NtWriteVirtualMemory to %p wrote %lu of %u bytes", dst, (ULONG)written, SPLIT_SIZE);
    for (i = 0; i < SPLIT_SIZE; i++)
        if (dst[i] != want[i]) FAIL("byte %d at %p is %#x, wanted %#x", i, dst + i, dst[i], want[i]);
    run_code(code, 0);
    VirtualFree(base, 0, MEM_RELEASE);
}

static void own_write_split(void)
{
    write_split(SPLIT_SHIFT);
}

static void own_write_split_below(void)
{
    write_split(-SPLIT_SHIFT);
}

static UINT32 *flip_page;
static volatile LONG flip_stop, flip_runs, flip_faults;

static LONG CALLBACK flip_fault(EXCEPTION_POINTERS *ptrs)
{
    EXCEPTION_RECORD *rec = ptrs->ExceptionRecord;

    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || rec->ExceptionInformation[0] != 8 ||
        rec->ExceptionInformation[1] - (ULONG_PTR)flip_page >= 8)
        return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement(&flip_faults);
    ptrs->ContextRecord->Pc = ptrs->ContextRecord->Lr;
    ptrs->ContextRecord->X0 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI flip_run(void *arg)
{
    InterlockedIncrement(&flip_runs);
    while (!flip_stop) run_code(flip_page, 0);
    return 0;
}

/* a call to an address between two instructions, which no protection of the page lets run */
static void run_misaligned(const char *what)
{
    LONG faults = flip_faults;

    run_code((UINT32 *)((BYTE *)flip_page + 2), 0);
    if (flip_faults != faults + 1)
        FAIL("%ld faults for a misaligned call into %s, wanted 1", flip_faults - faults, what);
}

static void exec_flip(void)
{
    HANDLE threads[FLIP_THREADS];
    void *handler;
    DWORD old;
    int i;

    flip_page = new_code_page();
    handler = AddVectoredExceptionHandler(1, flip_fault);
    if (!VirtualProtect(flip_page, 0x1000, PAGE_EXECUTE_READ, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
    for (i = 0; i < FLIP_THREADS; i++)
        if (!(threads[i] = CreateThread(NULL, 0, flip_run, NULL, 0, NULL))) FAIL("CreateThread: error %lu", GetLastError());
    while (flip_runs < FLIP_THREADS) SwitchToThread();
    for (i = 0; i < FLIP_ROUNDS; i++)
    {
        if (!VirtualProtect(flip_page, 0x1000, PAGE_EXECUTE_READWRITE, &old) ||
            !VirtualProtect(flip_page, 0x1000, PAGE_EXECUTE_READ, &old))
            FAIL("VirtualProtect: error %lu", GetLastError());
    }
    flip_stop = 1;
    WaitForMultipleObjects(FLIP_THREADS, threads, TRUE, INFINITE);
    for (i = 0; i < FLIP_THREADS; i++) CloseHandle(threads[i]);
    if (flip_faults) FAIL("%ld faults on a page that always was executable", flip_faults);
    run_misaligned("an executable page");
    if (!VirtualProtect(flip_page, 0x1000, PAGE_EXECUTE_READWRITE, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
    run_code(flip_page, 0);
    run_misaligned("a writable and executable page");
    flip_faults = 0;
    if (!VirtualProtect(flip_page, 0x1000, PAGE_READONLY, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
    run_code(flip_page, 0);
    if (flip_faults != 1) FAIL("%ld faults for a call into a read-only page, wanted 1", flip_faults);
    RemoveVectoredExceptionHandler(handler);
    VirtualFree(flip_page, 0, MEM_RELEASE);
}

static UINT32 *read_page;

static void run_native(void)
{
    run_code(read_page, 0);
}

static void own_read(void)
{
    static const char data[] = "wine-build smoke test";

    read_page = new_code_page();
    read_own((BYTE *)read_page + 0x800, data, sizeof(data));
    run_code(read_page, 0);
    VirtualFree(read_page, 0, MEM_RELEASE);
}
#elif defined(__x86_64__)
/* The thunk lld puts in front of an exported ARM64EC function for x86_64 callers, which
 * GetProcAddress() returns: mov rax, rsp; mov [rax+0x20], rbx; push rbp; pop rbp; jmp rel32 */
static const BYTE ec_thunk[] = { 0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x5d, 0xe9 };
static const BYTE crc_data[] = "wine-build smoke test";
static DWORD (WINAPI *crc)(DWORD, const BYTE *, LONG);
static BYTE *crc_code, crc_bytes[16];
static DWORD crc_want;

/* RtlComputeCrc32's ARM64EC code, which FEX runs natively when x86_64 code calls it */
static void find_crc(void)
{
    BOOLEAN (WINAPI *is_ec)(const void *) = ntdll_proc("RtlIsEcCode");
    BYTE *thunk = ntdll_proc("RtlComputeCrc32");
    INT32 rel;

    if (crc_code) return;
    if (memcmp(thunk, ec_thunk, sizeof(ec_thunk))) FAIL("RtlComputeCrc32 at %p is not an export thunk", thunk);
    memcpy(&rel, thunk + sizeof(ec_thunk), sizeof(rel));
    crc_code = thunk + sizeof(ec_thunk) + sizeof(rel) + rel;
    if (!is_ec(crc_code)) FAIL("RtlComputeCrc32's code at %p is not ARM64EC code", crc_code);
    crc = (void *)thunk;
    memcpy(crc_bytes, crc_code, sizeof(crc_bytes));
    crc_want = crc(0, crc_data, sizeof(crc_data));
}

static void run_native(void)
{
    DWORD got = crc(0, crc_data, sizeof(crc_data));

    if (got != crc_want) FAIL("RtlComputeCrc32 returned %#lx, wanted %#lx", got, crc_want);
}

/* makes the code's page writable and executable and runs the code, which makes Wine map the page
 * executable; returns the old protection */
static DWORD protect_crc(void)
{
    DWORD old;

    find_crc();
    if (!VirtualProtect(crc_code, sizeof(crc_bytes), PAGE_EXECUTE_READWRITE, &old))
        FAIL("VirtualProtect: error %lu", GetLastError());
    run_native();
    return old;
}

static void restore_crc(DWORD old)
{
    DWORD prot;

    if (!VirtualProtect(crc_code, sizeof(crc_bytes), old, &prot)) FAIL("VirtualProtect back: error %lu", GetLastError());
    if (memcmp(crc_code, crc_bytes, sizeof(crc_bytes))) FAIL("RtlComputeCrc32's code changed");
    run_native();
}

/* writes the code back unchanged and runs it after each write */
static void write_rounds(HANDLE process, BOOL check_denied)
{
    DWORD old = protect_crc();
    int round;

    for (round = 1; round <= WRITE_ROUNDS; round++)
    {
        write_own(process, crc_code, crc_bytes, sizeof(crc_bytes));
        run_native();
    }
    if (check_denied) write_denied(crc_code, crc_bytes, sizeof(crc_bytes));
    restore_crc(old);
}

static void own_write(void)
{
    write_rounds(GetCurrentProcess(), FALSE);
}

static void own_write_handle(void)
{
    HANDLE process = open_own();

    write_rounds(process, TRUE);
    CloseHandle(process);
}

/* reads the code's own bytes into it */
static void own_read(void)
{
    DWORD old = protect_crc();

    read_own(crc_code, crc_bytes, sizeof(crc_bytes));
    restore_crc(old);
}
#endif

/* KEY_VALUE_PARTIAL_INFORMATION and UNICODE_STRING of Wine's winternl.h */
struct value_info
{
    ULONG title;
    ULONG type;
    ULONG size;
    BYTE data[1];
};

struct unicode_string
{
    USHORT length;
    USHORT max_length;
    const WCHAR *buffer;
};

static HKEY reply_key;

/* sets the value the queries read; its bytes differ from page to page */
static void set_value(DWORD size)
{
    static BYTE data[REPLY_LARGE];
    LSTATUS ret;
    DWORD i;

    for (i = 0; i < size; i++) data[i] = (BYTE)(i * 7 + (i >> 8) * 13 + size);
    if (!reply_key && (ret = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\wine-build-smoke", 0, NULL,
                                             REG_OPTION_VOLATILE, KEY_ALL_ACCESS, NULL, &reply_key, NULL)))
        FAIL("RegCreateKeyExW: error %ld", ret);
    if ((ret = RegSetValueExW(reply_key, L"reply", 0, REG_BINARY, data, size)))
        FAIL("RegSetValueExW of %lu bytes: error %ld", size, ret);
}

static LONG query_value(struct value_info *info, DWORD size)
{
    static const struct unicode_string name = { 10, 12, L"reply" };
    LONG (WINAPI *query)(HANDLE, const struct unicode_string *, int, void *, ULONG, ULONG *) =
        ntdll_proc("NtQueryValueKey");
    ULONG len;

    return query(reply_key, &name, 2 /* KeyValuePartialInformation */, info,
                 offsetof(struct value_info, data) + size, &len);
}

static void check_value(const struct value_info *info, DWORD size)
{
    DWORD i;

    if (info->type != REG_BINARY || info->size != size)
        FAIL("%lu bytes into %p: type %lu, size %lu", size, info, info->type, info->size);
    for (i = 0; i < size; i++)
        if (info->data[i] != (BYTE)(i * 7 + (i >> 8) * 13 + size))
            FAIL("%lu bytes into %p: byte %lu is %#x", size, info, i, info->data[i]);
}

/* queries the value into info, then into plain memory, which fails when a part of the first reply
 * is still in the pipe */
static void query_twice(struct value_info *info, DWORD size)
{
    static union
    {
        struct value_info info;
        BYTE data[offsetof(struct value_info, data) + REPLY_LARGE];
    } plain;
    LONG status;

    set_value(size);
    if ((status = query_value(info, size))) FAIL("%lu bytes into %p: status %#lx", size, info, status);
    check_value(info, size);
    if ((status = query_value(&plain.info, size))) FAIL("%lu bytes, plain query: status %#lx", size, status);
    check_value(&plain.info, size);
}

static void watch_reply(void)
{
    static const DWORD sizes[] = { REPLY_SMALL, REPLY_LARGE };
    BYTE *base = VirtualAlloc(NULL, REPLY_PAGES * 0x1000, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    BYTE *info = base + 0x1100;
    void *pages[REPLY_PAGES];
    ULONG_PTR count, want;
    ULONG page_size;
    int i;

    if (!base) FAIL("VirtualAlloc: error %lu", GetLastError());
    for (i = 0; i < 2; i++)
    {
        memset(base, 1, REPLY_PAGES * 0x1000);
        if (ResetWriteWatch(base, REPLY_PAGES * 0x1000)) FAIL("ResetWriteWatch: error %lu", GetLastError());
        query_twice((struct value_info *)info, sizes[i]);
        count = REPLY_PAGES;
        if (GetWriteWatch(0, base, REPLY_PAGES * 0x1000, pages, &count, &page_size))
            FAIL("GetWriteWatch: error %lu", GetLastError());
        want = (0x100 + offsetof(struct value_info, data) + sizes[i] + 0xfff) / 0x1000;
        if (count != want || pages[0] != base + 0x1000)
            FAIL("%lu bytes: %lu pages from %p count as written, wanted %lu from %p", sizes[i], (ULONG)count,
                 count ? pages[0] : NULL, (ULONG)want, base + 0x1000);
    }
    VirtualFree(base, 0, MEM_RELEASE);
}

#if defined(__aarch64__) && !defined(__arm64ec__)
static void exec_reply(void)
{
    UINT32 *page = new_code_page();
    LONG status;
    DWORD old;

    query_twice((struct value_info *)(page + 0x200), REPLY_SMALL);
    run_code(page, 0);
    if (!VirtualProtect(page, 0x1000, PAGE_READONLY, &old)) FAIL("VirtualProtect: error %lu", GetLastError());
    status = query_value((struct value_info *)(page + 0x200), REPLY_SMALL);
    if (status != STATUS_ACCESS_VIOLATION_)
        FAIL("a query into a read-only page: status %#lx, wanted %#lx", status, STATUS_ACCESS_VIOLATION_);
    VirtualFree(page, 0, MEM_RELEASE);
}
#endif

static HPALETTE (WINAPI *pCreatePalette)(const LOGPALETTE *);
static BOOL (WINAPI *pResizePalette)(HPALETTE, UINT);
static BOOL (WINAPI *pDeleteObject)(HGDIOBJ);

/* the time to grow a palette from GROW_SIZE / 2 to GROW_SIZE in <steps> equal steps, in milliseconds */
static double grow_ms(int steps)
{
    LOGPALETTE one = { 0x300, 1 };
    LARGE_INTEGER start, end, freq;
    const UINT half = GROW_SIZE / 2 / sizeof(PALETTEENTRY);
    HPALETTE palette;
    int i;

    if (!(palette = pCreatePalette(&one))) FAIL("CreatePalette: error %lu", GetLastError());
    if (!pResizePalette(palette, half)) FAIL("ResizePalette to %u entries failed", half);
    QueryPerformanceCounter(&start);
    for (i = 1; i <= steps; i++)
        if (!pResizePalette(palette, half + half / steps * i)) FAIL("ResizePalette, step %d of %d failed", i, steps);
    QueryPerformanceCounter(&end);
    QueryPerformanceFrequency(&freq);
    pDeleteObject(palette);
    return (end.QuadPart - start.QuadPart) * 1000.0 / freq.QuadPart;
}

static void grow(void)
{
    HMODULE gdi32 = LoadLibraryA("gdi32.dll");
    double few = 1e9, many = 1e9, ms;
    int round;

    if (!gdi32) FAIL("LoadLibrary gdi32.dll: error %lu", GetLastError());
    pCreatePalette = (void *)GetProcAddress(gdi32, "CreatePalette");
    pResizePalette = (void *)GetProcAddress(gdi32, "ResizePalette");
    pDeleteObject = (void *)GetProcAddress(gdi32, "DeleteObject");
    if (!pCreatePalette || !pResizePalette || !pDeleteObject) FAIL("gdi32 has no palette functions");

    for (round = 0; round < GROW_ROUNDS; round++)
    {
        if ((ms = grow_ms(GROW_FEW)) < few) few = ms;
        if ((ms = grow_ms(GROW_MANY)) < many) many = ms;
    }
    printf("wine-build smoke test: %s grew a native block by %d MB in %.2f ms in %d steps, in %.2f ms in %d: ratio %.2f\n",
           ARCH, GROW_SIZE / 2 >> 20, many, GROW_MANY, few, GROW_FEW, many / few);
    if (many > GROW_MAX_RATIO * few)
        FAIL("growing a native block costs a copy per step, ratio %.2f, limit %.1f", many / few, GROW_MAX_RATIO);
    FreeLibrary(gdi32);
}

#ifndef __i386__
#define WORK_LIST_FLUSH 0x80000000u

/* CROSS_PROCESS_WORK_HDR and CROSS_PROCESS_WORK_ENTRY of Wine's winternl.h */
struct __attribute__((aligned(8))) work_header
{
    UINT first;
    UINT counter;
};

struct work_entry
{
    UINT next;
    UINT id;
    ULONGLONG addr;
    ULONGLONG size;
    UINT args[4];
};

static void work_list(void)
{
    BOOLEAN (WINAPI *request_flush)(struct work_header *) = ntdll_proc("RtlWow64RequestCrossProcessHeavyFlush");
    BOOLEAN (WINAPI *push)(struct work_header *, struct work_entry *, void **) =
        ntdll_proc("RtlWow64PushCrossProcessWorkOntoWorkList");
    struct work_entry *(WINAPI *pop_all)(struct work_header *, BOOLEAN *) =
        ntdll_proc("RtlWow64PopAllCrossProcessWorkFromWorkList");
    struct
    {
        struct work_header work;
        struct work_entry entries[2];
    } list;
    struct work_entry *entry;
    BOOLEAN flush = FALSE;
    void *unused;
    UINT next;
    int i;

    memset(&list, 0, sizeof(list));
    request_flush(&list.work);
    for (i = 0; i < 2; i++) push(&list.work, &list.entries[i], &unused);
    entry = pop_all(&list.work, &flush);
    if (!flush) FAIL("the flush request is lost");
    for (i = 0; i < 2; i++)
    {
        if (entry != &list.entries[i])
            FAIL("entry %d is at offset %#lx, wanted %#lx", i, (ULONG)((char *)entry - (char *)&list),
                 (ULONG)((char *)&list.entries[i] - (char *)&list));
        next = entry->next & ~WORK_LIST_FLUSH;
        entry = (struct work_entry *)((char *)&list.work + next);
    }
    if (next) FAIL("the list goes on after its last entry, at offset %#x", next);
}
#endif

static void linux_uname(void)
{
    static const DWORD code[] =
    {
        0xaa0003e9, /* mov x9, x0 */
        0xf9400128, /* ldr x8, [x9] */
        0xf9400520, /* ldr x0, [x9, #8] */
        0xd4000001, /* svc #0 */
        0xf9000920, /* str x0, [x9, #16] */
        0x52800000, /* mov w0, #0 */
        0xd65f03c0, /* ret */
    };
    static const char want[6][65] =
    {
        "Linux", "localhost", "6.12.0", "#1 SMP PREEMPT_DYNAMIC Sun Nov 17 22:15:08 UTC 2024", "aarch64", "(none)"
    };
    LONG (WINAPI **unix_call)(ULONG64, unsigned int, void *) = ntdll_proc("__wine_unix_call_dispatcher");
    struct { ULONG64 number, arg; LONG64 ret; } params;
    char names[6][65], *mem = NULL;
    ULONG64 funcs[2];
    ULONG_PTR addr;
    unsigned int i, j;

    /* bit 31 of the address has to be clear, else macOS sees no call of its own in it */
    for (addr = 0x10000000; !mem && addr < 0x70000000; addr += 0x1000000)
        mem = VirtualAlloc((void *)addr, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!mem) FAIL("no memory for the code, error %lu", GetLastError());
    for (i = 0; i < 2; i++)
    {
        char *func = mem + (i ? 0x1000 : 24);

        memcpy(func, code, sizeof(code));
        FlushInstructionCache(GetCurrentProcess(), func, sizeof(code));
        funcs[i] = (ULONG_PTR)func;
    }
    for (i = 0; i < 2; i++)
    {
        memset(names, 0xcc, sizeof(names));
        params.number = 160;
        params.arg = (ULONG_PTR)names;
        params.ret = 1;
        (*unix_call)((ULONG_PTR)funcs, i, &params);
        if (params.ret) FAIL("uname() of code %u returned %ld", i, (LONG)params.ret);
        for (j = 0; j < 6; j++)
            if (memcmp(names[j], want[j], sizeof(want[j])))
                FAIL("string %u of code %u is '%.64s', wanted '%s'", j, i, names[j], want[j]);
        params.number = 172;
        (*unix_call)((ULONG_PTR)funcs, i, &params);
        if (params.ret != -38) FAIL("getpid() of code %u returned %ld, wanted -38", i, (LONG)params.ret);
    }
    VirtualFree(mem, 0, MEM_RELEASE);
}

static void globalroot(void)
{
    static const WCHAR *prefixes[] = { L"\\\\.\\GLOBALROOT\\??\\", L"\\\\?\\GLOBALROOT\\??\\", L"\\GLOBAL??\\" };
    LONG (WINAPI *open_file)(HANDLE *, ACCESS_MASK, void *, void *, ULONG, ULONG) = ntdll_proc("NtOpenFile");
    struct unicode_string name;
    struct { ULONG len; HANDLE root; void *name; ULONG attr; void *sd, *qos; } attr = { sizeof(attr), 0, &name, 0x40 };
    WCHAR path[MAX_PATH + 32];
    ULONG_PTR io[2];
    DWORD size, len;
    HANDLE file;
    char data[2];
    int i;

    for (i = 0; i < 3; i++)
    {
        len = lstrlenW(lstrcpyW(path, prefixes[i]));
        size = GetModuleFileNameW(NULL, path + len, MAX_PATH);
        if (!size || size == MAX_PATH) FAIL("no path of the program, error %lu", GetLastError());
        if (i < 2) file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        else
        {
            name.buffer = path;
            name.length = name.max_length = (len + size) * sizeof(WCHAR);
            /* FILE_SYNCHRONOUS_IO_NONALERT */
            SetLastError(open_file(&file, GENERIC_READ | SYNCHRONIZE, &attr, io, FILE_SHARE_READ, 0x20));
            if (GetLastError()) file = INVALID_HANDLE_VALUE;
        }
        if (file == INVALID_HANDLE_VALUE) FAIL("%ls does not open, error %#lx", path, GetLastError());
        if (!ReadFile(file, data, 2, &size, NULL) || size != 2 || memcmp(data, "MZ", 2))
            FAIL("%ls is not the program", path);
        CloseHandle(file);
    }
}

static DWORD WINAPI clock_thread(void *newest)
{
    return read_clock(newest, 0);
}

static void clock_order(void)
{
    static LONG64 newest;
    HANDLE threads[CLOCK_THREADS];
    DWORD back;
    int i;

    for (i = 0; i < CLOCK_THREADS; i++)
        if (!(threads[i] = CreateThread(NULL, 0, clock_thread, &newest, 0, NULL)))
            FAIL("CreateThread: error %lu", GetLastError());
    WaitForMultipleObjects(CLOCK_THREADS, threads, TRUE, INFINITE);
    for (i = 0; i < CLOCK_THREADS; i++)
    {
        if (!GetExitCodeThread(threads[i], &back) || back)
            FAIL("thread %d read a value %lu below one from another thread", i, back);
        CloseHandle(threads[i]);
    }
}

#if defined(__aarch64__) && !defined(__arm64ec__)
static void clock_agree(const char *arch)
{
    HANDLE waits[2];
    ULONGLONG start;
    DWORD back, wait;

    start_x86(arch);
    waits[0] = other.order->done;
    waits[1] = other.process;
    other.order->type = ORDER_CLOCK;
    SetEvent(other.order->go);
    start = GetTickCount64();
    do
    {
        if ((back = read_clock(&other.order->clock, 1)))
            FAIL("a value of the system call is %lu below one from the %s program", back, arch);
        if ((wait = WaitForMultipleObjects(2, waits, FALSE, 0)) == WAIT_OBJECT_0 + 1)
            FAIL("the %s program has ended", arch);
        if (wait == WAIT_TIMEOUT && GetTickCount64() - start > OTHER_ORDER_MS)
            FAIL("the %s program does not end its reads", arch);
    } while (wait != WAIT_OBJECT_0);
    if (other.order->result)
        FAIL("a value of the %s program is %lu below one from the system call", arch, other.order->result);
    end_other();
}

static void clock_agree_x86(void)
{
    clock_agree("i686");
}

static void clock_agree_x64(void)
{
    clock_agree("x86_64");
}
#endif

static void clock_pointers(void)
{
    LONG (WINAPI *query)(LARGE_INTEGER *, LARGE_INTEGER *) = ntdll_proc("NtQueryPerformanceCounter");
    LARGE_INTEGER counter = { 0 }, end, rate = { 0 }, *none, *odd, *half, *guard;
    BYTE *pages = VirtualAlloc(NULL, 0x3000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD old;
    LONG status;
    int i;

    if (!pages) FAIL("VirtualAlloc: error %lu", GetLastError());
    odd = (LARGE_INTEGER *)(pages + 1);
    half = (LARGE_INTEGER *)(pages + 0x1000 - 4);
    none = (LARGE_INTEGER *)(pages + 0x1000);
    guard = (LARGE_INTEGER *)(pages + 0x2000);

#define CHECK_QUERY(counter, rate, want) do { \
        if ((status = query(counter, rate)) != (want)) \
            FAIL("query(" #counter ", " #rate "), pass %d: status %#lx, wanted %#lx", i, status, (LONG)(want)); \
    } while (0)

    for (i = 0; i < 2; i++)
    {
        if (!VirtualProtect(none, 0x1000, i ? PAGE_READONLY : PAGE_NOACCESS, &old))
            FAIL("VirtualProtect: error %lu", GetLastError());
        CHECK_QUERY(NULL, NULL, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(NULL, &rate, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(none, NULL, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(none, &rate, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(half, NULL, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(&counter, none, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(&counter, half, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(&counter, (LARGE_INTEGER *)8, STATUS_ACCESS_VIOLATION_);
        CHECK_QUERY(&counter, NULL, 0);
        CHECK_QUERY(odd, &rate, 0);
        CHECK_QUERY(&end, odd + 1, 0);
        if (odd->QuadPart < counter.QuadPart || odd->QuadPart > end.QuadPart)
            FAIL("the value at an odd address is not between those around it");
        if (rate.QuadPart != CLOCK_RATE || odd[1].QuadPart != CLOCK_RATE)
            FAIL("the frequency is %lu and %lu, wanted %d", rate.LowPart, odd[1].LowPart, CLOCK_RATE);

        if (!VirtualProtect(guard, 0x1000, PAGE_READWRITE | PAGE_GUARD, &old))
            FAIL("VirtualProtect: error %lu", GetLastError());
        if (i) CHECK_QUERY(&counter, guard, STATUS_GUARD_PAGE_VIOLATION_);
        else CHECK_QUERY(guard, NULL, STATUS_GUARD_PAGE_VIOLATION_);
        CHECK_QUERY(guard, guard + 1, 0);
    }
#undef CHECK_QUERY
    VirtualFree(pages, 0, MEM_RELEASE);
}

#ifdef __x86_64__
static BYTE *clock_page;
static LONG clock_faults;

static LONG CALLBACK clock_fault(EXCEPTION_POINTERS *ptrs)
{
    EXCEPTION_RECORD *rec = ptrs->ExceptionRecord;

    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->ExceptionInformation[1] == (ULONG_PTR)clock_page)
        clock_faults++;
    return EXCEPTION_CONTINUE_SEARCH;
}

static void clock_counter(void)
{
    /* xnu's _COMM_PAGE_CONT_HWCLOCK and _COMM_PAGE_CONT_HW_TIMEBASE */
    const volatile BYTE *is_continuous = (const BYTE *)0xfffffc091;
    const volatile ULONGLONG *offset = (const ULONGLONG *)0xfffffc0a8;
    LONG (WINAPI *query)(LARGE_INTEGER *, LARGE_INTEGER *) = ntdll_proc("NtQueryPerformanceCounter");
    LONG want = *is_continuous && !*offset;
    void *handler = AddVectoredExceptionHandler(1, clock_fault);

    if (!(clock_page = VirtualAlloc(NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS)))
        FAIL("VirtualAlloc: error %lu", GetLastError());
    query((LARGE_INTEGER *)clock_page, NULL);
    RemoveVectoredExceptionHandler(handler);
    VirtualFree(clock_page, 0, MEM_RELEASE);
    if (clock_faults != want)
        FAIL("ntdll %s the counter, macOS's clock is %sthe counter", clock_faults ? "reads" : "does not read",
             want ? "" : "not ");
    printf("wine-build smoke test: %s reads the clock %s\n", ARCH,
           want ? "from the counter" : "with a system call, as macOS's clock is not the counter");
}
#endif

static const struct
{
    const char *name;
    void (*proc)(void);
} cases[] =
{
    { "selectors", selectors },
    { "grow", grow },
    { "watch-reply", watch_reply },
    { "own-watch", own_watch },
    { "other-write", other_write },
    { "other-watch", other_watch },
    { "other-watch-exec", other_watch_exec },
    { "other-suspended", other_suspended },
    { "other-rewrite", other_rewrite },
    { "other-protect", other_protect },
#if defined(__aarch64__) && !defined(__arm64ec__)
    { "other-protect-x86", other_protect_x86 },
    { "other-protect-x64", other_protect_x64 },
    { "other-commit-x86", other_commit_x86 },
    { "other-commit-x64", other_commit_x64 },
    { "other-free-x86", other_free_x86 },
    { "other-free-x64", other_free_x64 },
    { "other-exec-x86", other_exec_x86 },
    { "other-exec-x64", other_exec_x64 },
    { "other-unmap-x86", other_unmap_x86 },
    { "other-unmap-x64", other_unmap_x64 },
    { "other-full-x86", other_full_x86 },
    { "other-full-x64", other_full_x64 },
    { "clock-agree-x86", clock_agree_x86 },
    { "clock-agree-x64", clock_agree_x64 },
#endif
    { "clock-order", clock_order },
    { "clock-pointers", clock_pointers },
    { "bad-watch-granularity", bad_watch_granularity },
    { "linux-uname", linux_uname },
    { "globalroot", globalroot },
#ifndef __x86_64__
    { "bad-context", bad_context },
#endif
#if defined(__i386__) || defined(__x86_64__)
    { "mxcsr", mxcsr },
#endif
    { "exception-stack", exception_stack },
    { "stack-overflow", stack_overflow },
#ifndef __i386__
    { "bad-watch-count", bad_watch_count },
    { "bad-watch-pages", bad_watch_pages },
    { "bad-free", bad_free },
    { "bad-flush", bad_flush },
    { "bad-map", bad_map },
    { "bad-map-image", bad_map_image },
    { "bad-query", bad_query },
    { "bad-region", bad_region },
    { "bad-working-set", bad_working_set },
    { "bad-dirty", bad_dirty },
#ifdef __x86_64__
    { "own-code", own_code },
    { "clock-counter", clock_counter },
    { "no-unwind", no_unwind },
#endif
    { "own-write", own_write },
    { "own-write-handle", own_write_handle },
#if defined(__aarch64__) && !defined(__arm64ec__)
    { "own-write-split", own_write_split },
    { "own-write-split-below", own_write_split_below },
    { "exec-reply", exec_reply },
    { "exec-flip", exec_flip },
    { "no-unwind", no_unwind },
#endif
    { "own-read", own_read },
    { "work-list", work_list },
#endif
};

int main(int argc, char **argv)
{
    unsigned int i;
    int arg, ran = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 3 && !strcmp(argv[1], OTHER_ARG))
        return other_main(ULongToHandle(strtoul(argv[2], NULL, 10)));
    if (argc == 3 && !strcmp(argv[1], EXCEPTION_STACK_ARG)) return exception_stack_main(argv[2]);
#if defined(__aarch64__) && !defined(__arm64ec__)
    if (argc == 3 && !strcmp(argv[1], NO_UNWIND_ARG)) return no_unwind_main(!strcmp(argv[2], "fault"));
#endif
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        for (arg = 1; arg < argc; arg++)
            if (!strcmp(argv[arg], cases[i].name)) break;
        if (argc > 1 && arg == argc) continue;
        current = cases[i].name;
        printf("wine-build smoke test: %s case %s\n", ARCH, current);
        cases[i].proc();
        ran++;
    }
    if (!ran)
    {
        printf("wine-build smoke test: %s no such case\n", ARCH);
        return 1;
    }
    printf("wine-build smoke test: %s ntdll cases passed\n", ARCH);
    return 0;
}
