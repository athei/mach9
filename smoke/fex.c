/* The program bundle-wine.sh builds for each x86 PE architecture and runs under
 * FEX, in its default mode, with FEX_SMCCHECKS=full and with full precision
 * x87, and with FEX_DISKCACHE=1, alone and with FEX_SMCCHECKS=full, for
 * decommit_race, cross_process_protect, rwx_write_race,
 * cross_process_write_race, rx_to_rwx_race, ss_selectors and
 * software_interrupts, and with FEX_DISKCACHE=1 for invalid_opcode, for x86_64
 * and then i686 on one cache, which both architectures must share. Its cases run
 * code in reserved memory and on guard pages, writes to compiled pages,
 * instructions FEX cannot decode or fetch whole, software interrupts that
 * programs may not raise, pages taken away or changed while code runs from
 * them, also by another process, which starts this program again as its child,
 * a write to a page while it compiles, also from another process, a page made
 * writable while it compiles, memory syscalls with their out-params on a
 * compiled page, queries of one and writes into one from this process and from a
 * child, code and protections a child changes, other syscalls and reads of files, pipes and
 * sockets that write their buffer on a compiled page, stores into a page that
 * another thread takes execute from, locked operations over a cache line
 * boundary, also on operands that fault, in the stack's guard pages or whose
 * writes are tracked, and ones that change an instruction later in their own
 * block, x87 code that a fault or a write to its own page interrupts, the x87
 * registers in the contexts of handlers and of GetThreadContext, the MMX and YMM
 * registers of a block that a fault of the program's or one of FEX's own
 * interrupts,
 * stores into the code's own page after instructions that must run once, a page
 * its code keeps storing to and whose code then changes, also one below code
 * that compiles before it, code whose pages are protected and written over and
 * over, mostly with the same bytes, also while threads run it or link to it, or
 * are taken away and given back with the same bytes, in a view of a section too,
 * and the time a call takes after that, more functions than FEX's lookup cache
 * has entries, some of them written over, calls of NULL in new threads and after
 * code was dropped,
 * returns into a function that another
 * thread changed during the call, a jump whose target becomes ARM64EC
 * code, code in a view of a section that the program, or a child, rewrites
 * through another view, with and without flushes of the instruction cache, also
 * around WriteProcessMemory, once the section's handles are closed also, and in
 * such a view that nothing can write, for which Wine must say so, the time a
 * compile takes for a long function against several short ones, the time stores
 * take beside code and calls take after file reads,
 * a fault in a mov from a memory offset, window-proc callbacks between fetch
 * faults FEX runs again, stores into the code's own page from a block that
 * spills and suspends of a thread in such a block, contexts of a thread that is
 * suspended where a block starts, IRETs to code selectors past
 * the end of their table, which must raise #GP, far jumps, calls and returns,
 * also with selectors that must raise it, a fault after a return into a block
 * with more than 1 MB of ARM64 code, functions whose IR is too large for one
 * block, x87 operations that must leave the callee-saved registers alone, x87
 * integer stores of NaN and out of range values, for i686 an errno write by
 * 64-bit code before a syscall and a fault,
 * loads of SS, on x86_64 also through IRETQ, with the selectors of Windows' GDT,
 * also on new threads, the processor count GetSystemInfo reports, which must
 * match its active processor mask, and a scan of the process's own memory, in a
 * child, which must not find FEX's, on x86_64 also not while FEX allocates code
 * buffers, and the memory that is left of many terminated threads.
 * FEX has hung on or got most of these wrong; the others guard behaviour that
 * already worked.
 *
 * The cases run in order in one process, or just those named on the command
 * line; trapped_write_other, cross_process_smc, cross_process_smc_wait,
 * cross_process_smc_threads, cross_process_smc_suspend, cross_process_rx,
 * cross_process_restore, cross_process_restore_twice, trapped_read_poll,
 * trapped_read_poll_other, cross_process_protect, cross_process_write_race,
 * alias_view_child, alias_view_child_writer, alias_view_child_ended, scan_memory
 * and code_buffer_scan also run the program as a child. Each prints its name
 * first. A failed case prints why and ends the process with 1; the usual failure
 * is a hang, and the last line then names the case. There is no watchdog thread,
 * since a stalled JIT stops that as well, so the caller's time limit ends a hang.
 * The exit code is 0 only when every case passed.
 *
 * Do not use TerminateThread on a thread that has just started, which can leave
 * the guest's loader lock held. */

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <winsock2.h>
#include <windows.h>
#include <psapi.h>

#if defined(__x86_64__)
#define ARCH "x86_64"
#define CTX_PC(c) ((c)->Rip)
#define CTX_SP(c) ((c)->Rsp)
#define CTX_CX(c) ((c)->Rcx)
#elif defined(__i386__)
#define ARCH "i686"
#define CTX_PC(c) ((c)->Eip)
#define CTX_SP(c) ((c)->Esp)
#define CTX_CX(c) ((c)->Ecx)
#else
#error "unknown architecture"
#endif

#define PAGE 0x1000
#define SLED_PAGES 16
#define SLED_SIZE (SLED_PAGES * PAGE)
#define AV EXCEPTION_ACCESS_VIOLATION
#define UD EXCEPTION_ILLEGAL_INSTRUCTION
#define FETCH EXCEPTION_EXECUTE_FAULT

/* How long the races run. Every cycle of the first takes about 3 ms under
 * FEX_SMCCHECKS=full. */
#define DECOMMIT_CYCLES 100
#define STALE_CALLS 100
#define RWX_ROUNDS 3000
#define RWX_ROUNDS_FULL 200
#define RWX_STORE_ROUNDS 5000
#define WRITE_ROUNDS 500
#define SPLIT_CODE_ROUNDS 200
#define COMPILER_THREADS 4
#define COMPILER_ROUNDS 200
#define WRITE_RACE_ROUNDS 20
#define GUARD_THREADS 2
#define GUARD_ROUNDS 100
#define CHILD_MS 1000
/* cross_process_protect: the pages of its code, so that a compile takes much
 * longer than a protect of the child, with fewer instructions than FEX compiles
 * at once, how many protects it keeps the times of, and of how many of its last
 * calls, which start long before the child's first protect */
#define PROTECT_PAGES 8
#define PROTECT_TIMES 16384
#define CALL_TIMES 65536
/* validated_page_below: the pages of code above its writable page, and how far
 * apart the functions there lie, one for each round */
#define VALIDATED_BELOW_PAGES 2
#define VALIDATED_BELOW_STRIDE 16
/* kept_code and its neighbours: the instructions of the long function, on four
 * pages and fewer than FEX compiles at once, the rounds, those of take_code,
 * kept_view and take_code_race, the writes and threads of kept_code_threads, the
 * rounds of link_race, ec_target and kept_cost, and the ratio that fails */
#define KEPT_INSTS 4000
#define KEPT_ROUNDS 600
#define KEPT_TAKEN_ROUNDS 20
#define KEPT_TAKE_RACE_ROUNDS 100
#define KEPT_WRITES 2000
#define KEPT_THREADS 4
#define LINK_ROUNDS 200
#define RETURN_ROUNDS 40
#define RETURN_MAX_RATIO 3.0
#define EC_TARGET_ROUNDS 20
#define KEPT_COST_ROUNDS 20
#define KEPT_MIN_RATIO 3.0
/* many_functions: the functions, more than the 8192 entries FEX's lookup cache
 * starts with, how far apart they lie, the step between two calls of those that
 * were written over, how often that happens, and for how long all are called
 * before each write. FEX looks at the size of the cache once a second. */
#define MANY_PAGES 48
#define MANY_STRIDE 16
#define MANY_FUNCS (MANY_PAGES * PAGE / MANY_STRIDE)
#define MANY_STEP 1567
#define MANY_ROUNDS 4
#define MANY_SECONDS 0.4
/* null_call: the threads, the rounds of each, and the alignment of its code */
#define NULL_CALL_THREADS 5
#define NULL_CALL_ROUNDS 5
#define NULL_CALL_ALIGN 0x800000
/* trapped_read_many: the trapped pages, more than the 408 entries of the list */
#define TRAPPED_MANY 600
/* trapped_read_poll and trapped_read_poll_other: how often they read in each way,
 * and how long their child waits before it sends */
#define POLL_ROUNDS 4
#define POLL_SEND_MS 30
/* cross_process_smc_threads: the flushes, fewer than the list has entries, of
 * how much memory each, and the rounds */
#define FLOOD_FLUSHES 300
#define FLOOD_SIZE 0x100000
#define FLOOD_ROUNDS 20
/* cross_process_smc_suspend: how often the child replaces the function */
#define SMC_SUSPEND_ROUNDS 5
/* split_lock: the threads and the locked adds of each */
#define SPLIT_THREADS 4
#define SPLIT_ADDS 10000
/* terminated_heaps: the threads it terminates in each way before it looks at the
 * memory, those it terminates then, and how far the process may grow by them */
#define HEAP_WARMUP 30
#define HEAP_THREADS 400
#define HEAP_MAX_GROWTH (8 * 1024 * 1024)
/* The alias_view cases: the size of a view and how often each rewrites its code */
#define ALIAS_SIZE 0x10000
#define ALIAS_ROUNDS 100
/* For how long alias_view_copy_protect repeats a protect of a page that is written */
#define ALIAS_RACE_MS 100
/* compile_cost: the instructions it compiles as one function and as COST_PARTS
 * functions, fewer than the 5000 FEX compiles at once (MaxInst), as FEX would
 * split a longer function and hide the growth, how far apart the short
 * functions and the rounds lie, the rounds, and the ratio that fails */
#define COST_INSTS 4800
#define COST_PARTS 8
#define COST_PART_STRIDE PAGE
#define COST_STRIDE 0x10000
#define COST_ROUNDS 10
#define COST_MAX_RATIO 2.5
/* store_cost: the calls of a round, more than the 129 stores FEX traps before
 * it leaves a page writable, the rounds, and the ratio that fails */
#define STORE_CALLS 2000
#define STORE_ROUNDS 5
#define STORE_MAX_RATIO 50.0
/* read_cost: the functions, the instructions of each, how far apart they lie,
 * the rounds, and the ratio that fails */
#define READ_FUNCS 500
#define READ_INSTS 50
#define READ_STRIDE 256
#define READ_COST_ROUNDS 10
#define READ_MAX_RATIO 10.0

/* cross_process_write_race: the sleds it compiles first, for how long a
 * compile takes, the size of each, the offset of its mov and its addps count,
 * lower under FEX_SMCCHECKS=full, which takes about 6 times as long to
 * compile each instruction. A compile of either takes 0.5 ms or more on a
 * current Mac, and the child's write about 0.15 ms. With FEX_DISKCACHE=1 it
 * races on after WRITE_RACE_ROUNDS until a write has landed in a call, for at
 * most WRITE_RACE_MAX_ROUNDS rounds and WRITE_RACE_SECONDS: on a hosted runner
 * the child's protect and write can take most of a compile. */
#define WRITE_RACE_SLEDS 3
#define WRITE_RACE_SIZE (4 * PAGE)
#define WRITE_RACE_MOV (8 * 15)
#define WRITE_RACE_ADDS 4800
#define WRITE_RACE_ADDS_FULL 1200
#define WRITE_RACE_MAX_ROUNDS 500
#define WRITE_RACE_SECONDS 2.0

static const char *current = "startup";

#define FAIL(...) do { \
        printf("wine-build smoke test: %s %s failed, line %d: ", ARCH, current, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
        TerminateProcess(GetCurrentProcess(), 1); \
    } while (0)

/* A fault with a pc in the code under test returns to its caller, as that code
 * is entered with a call and leaves the stack alone. Any other fault ends the
 * case. */
static volatile ULONG_PTR code_lo, code_hi;
static volatile LONG faults, fetch_faults, read_faults, guards, read_guards;
static volatile DWORD fault_code, fault_params;
static volatile ULONG_PTR fault_info0, fault_info1, fault_pc, fault_cx;
static volatile ULONG_PTR guard_info0, guard_info1, guard_pc;

static LONG CALLBACK handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    CONTEXT *c = e->ContextRecord;
    ULONG_PTR pc = (ULONG_PTR)CTX_PC(c);
    ULONG_PTR *sp = (ULONG_PTR *)(ULONG_PTR)CTX_SP(c);

    if (r->ExceptionCode == EXCEPTION_GUARD_PAGE)
    {
        InterlockedIncrement(&guards);
        if (r->ExceptionInformation[0] != FETCH) InterlockedIncrement(&read_guards);
        guard_info0 = r->ExceptionInformation[0];
        guard_info1 = r->ExceptionInformation[1];
        guard_pc = pc;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (r->ExceptionCode != AV && r->ExceptionCode != UD) return EXCEPTION_CONTINUE_SEARCH;
    if (pc < code_lo || pc >= code_hi)
        FAIL("exception %#lx at %p outside the code, [0]=%p [1]=%p", r->ExceptionCode, (void *)pc,
             (void *)r->ExceptionInformation[0], (void *)r->ExceptionInformation[1]);

    InterlockedIncrement(&faults);
    fault_code = r->ExceptionCode;
    fault_params = r->NumberParameters;
    fault_info0 = r->ExceptionInformation[0];
    fault_info1 = r->ExceptionInformation[1];
    fault_pc = pc;
    fault_cx = (ULONG_PTR)CTX_CX(c);
    /* After the fields, which decommit_race reads once it sees this count */
    if (r->ExceptionCode == AV && r->ExceptionInformation[0] == FETCH) InterlockedIncrement(&fetch_faults);
    if (r->ExceptionCode == AV && r->ExceptionInformation[0] == 0) InterlockedIncrement(&read_faults);
    CTX_PC(c) = *sp;
    CTX_SP(c) += sizeof(*sp);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static BYTE *new_pages(SIZE_T size, DWORD prot)
{
    BYTE *p = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, prot);

    if (!p) FAIL("VirtualAlloc: %lu", GetLastError());
    return p;
}

static void protect(void *p, SIZE_T size, DWORD prot)
{
    DWORD old;

    if (!VirtualProtect(p, size, prot, &old)) FAIL("VirtualProtect: %lu", GetLastError());
}

static void set_code(void *p, SIZE_T size)
{
    code_lo = (ULONG_PTR)p;
    code_hi = (ULONG_PTR)p + size;
}

static void spin(unsigned int n)
{
    volatile unsigned int i;

    for (i = 0; i < n; i++);
}

/* mov eax, value; ret */
static void put_code(BYTE *p, int value)
{
    p[0] = 0xb8;
    memcpy(p + 1, &value, 4);
    p[5] = 0xc3;
}

static void check_fault(DWORD code, const void *pc, ULONG_PTR info0, const void *info1)
{
    if (faults != 1 || fault_code != code || fault_pc != (ULONG_PTR)pc)
        FAIL("%ld faults, code %#lx pc %p, wanted one %#lx at %p", faults, fault_code,
             (void *)fault_pc, code, pc);
    if (code == AV && (fault_params != 2 || fault_info0 != info0 || fault_info1 != (ULONG_PTR)info1))
        FAIL("%lu parameters, [0]=%p [1]=%p, wanted 2, %p %p", fault_params, (void *)fault_info0,
             (void *)fault_info1, (void *)info0, info1);
}

static void check_guard(const char *what, void *addr, int want, int got)
{
    if (guards != 1 || guard_info0 != FETCH || guard_info1 != (ULONG_PTR)addr
            || guard_pc != (ULONG_PTR)addr)
        FAIL("%s: %ld guard exceptions, [0]=%p [1]=%p pc %p, wanted one at %p", what, guards,
             (void *)guard_info0, (void *)guard_info1, (void *)guard_pc, addr);
    if (got != want) FAIL("%s: returned %d, wanted %d", what, got, want);
    if (faults) FAIL("%s: %ld faults, [0]=%p [1]=%p", what, faults, (void *)fault_info0,
                     (void *)fault_info1);
}

/* Falls through the end of a committed page into a reserved one */
static void reserved_fall_through(void)
{
    BYTE *base = VirtualAlloc(NULL, 2 * PAGE, MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    void (*fn)(void) = (void *)base;

    if (!base || !VirtualAlloc(base, PAGE, MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        FAIL("VirtualAlloc: %lu", GetLastError());
    memset(base, 0x90, PAGE);
    set_code(base, 2 * PAGE);
    fn();
    check_fault(AV, base + PAGE, FETCH, base + PAGE);
}

static void reserved_call(void)
{
    BYTE *base = VirtualAlloc(NULL, 2 * PAGE, MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    void (*fn)(void) = (void *)base;

    if (!base) FAIL("VirtualAlloc: %lu", GetLastError());
    set_code(base, 2 * PAGE);
    fn();
    check_fault(AV, base, FETCH, base);
}

/* An executable guard page holding code in private memory */
static void guard_call(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    int r;

    put_code(page, 7);
    set_code(page, PAGE);
    protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
    r = fn();
    check_guard("first call", page, 7, r);
    r = fn();
    check_guard("second call", page, 7, r);
}

/* The same in a view of a section */
static void guard_view(void)
{
    HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 0x10000, NULL);
    BYTE *rw = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0x10000);
    BYTE *rx = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, 0x10000);
    int (*fn)(void) = (void *)rx;
    int r;

    if (!rw || !rx) FAIL("MapViewOfFile: %lu", GetLastError());
    put_code(rw, 7);
    set_code(rx, 0x10000);
    protect(rx, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
    r = fn();
    check_guard("first call", rx, 7, r);
    r = fn();
    check_guard("second call", rx, 7, r);
}

/* Falls through the end of a page into a guard page */
static void guard_fall_through(void)
{
    BYTE *base = new_pages(2 * PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)base;
    int r;

    memset(base, 0x90, PAGE);
    put_code(base + PAGE, 8);
    set_code(base, 2 * PAGE);
    protect(base, PAGE, PAGE_EXECUTE_READ);
    protect(base + PAGE, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
    r = fn();
    check_guard("call", base + PAGE, 8, r);
}

/* RWX and guard, then a write to the code once the guard is gone */
static void guard_smc(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    int r;

    put_code(page, 9);
    set_code(page, PAGE);
    protect(page, PAGE, PAGE_EXECUTE_READWRITE | PAGE_GUARD);
    r = fn();
    check_guard("first call", page, 9, r);
    put_code(page, 10);
    r = fn();
    check_guard("after the write", page, 10, r);
}

/* A data read uses up the guard, and the code then just runs */
static void guard_read_then_call(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    BYTE value;
    int r;

    put_code(page, 19);
    set_code(page, PAGE);
    protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
    value = *(volatile BYTE *)page;
    if (guards != 1 || guard_info0 != 0 || value != 0xb8)
        FAIL("read: %ld guard exceptions, [0]=%p value %#x", guards, (void *)guard_info0, value);
    r = fn();
    if (r != 19 || guards != 1 || faults)
        FAIL("call: returned %d, %ld guard exceptions, %ld faults", r, guards, faults);
}

/* The same on an RWX page after an RX one, after a call to code at the end of
 * the RX page, which counts the RWX page among the pages of its code without
 * reading it. A write to the code once it ran has to change it. Only FEX's
 * default mode traps writes for that; FEX_SMCCHECKS=full checks the code of
 * each block instead and passes without the trap. */
static void guard_after_block_smc(void)
{
    BYTE *base = new_pages(2 * PAGE, PAGE_READWRITE);
    int (*first)(void) = (void *)(base + PAGE - 6);
    int (*second)(void) = (void *)(base + PAGE);
    BYTE value;
    int r;

    put_code(base + PAGE - 6, 1);
    put_code(base + PAGE, 2);
    set_code(base, 2 * PAGE);
    protect(base, PAGE, PAGE_EXECUTE_READ);
    protect(base + PAGE, PAGE, PAGE_EXECUTE_READWRITE | PAGE_GUARD);
    r = first();
    if (r != 1 || guards) FAIL("first page: returned %d, %ld guard exceptions", r, guards);
    value = *(volatile BYTE *)(base + PAGE);
    if (guards != 1 || guard_info0 != 0 || value != 0xb8)
        FAIL("read: %ld guard exceptions, [0]=%p value %#x", guards, (void *)guard_info0, value);
    r = second();
    if (r != 2) FAIL("second page: returned %d", r);
    put_code(base + PAGE, 3);
    r = second();
    if (r != 3 || guards != 1 || faults)
        FAIL("after the write: returned %d, %ld guard exceptions, %ld faults", r, guards, faults);
}

/* Each protect arms the guard again, over a page that has compiled code */
static void guard_rearm(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    int i, r;

    put_code(page, 20);
    set_code(page, PAGE);
    for (i = 1; i <= 100; i++)
    {
        protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
        r = fn();
        if (r != 20 || guards != i || guard_info0 != FETCH || faults)
            FAIL("round %d: returned %d, %ld guard exceptions, [0]=%p, %ld faults", i, r, guards,
                 (void *)guard_info0, faults);
        r = fn();
        if (r != 20 || guards != i)
            FAIL("round %d, second call: returned %d, %ld guard exceptions", i, r, guards);
    }
}

/* A guard page that is not executable: the guard's exception, then the fault */
static void guard_noexec(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    void (*fn)(void) = (void *)page;

    put_code(page, 21);
    set_code(page, PAGE);
    protect(page, PAGE, PAGE_READWRITE | PAGE_GUARD);
    fn();
    if (guards != 1 || guard_info0 != FETCH || guard_info1 != (ULONG_PTR)page)
        FAIL("%ld guard exceptions, [0]=%p", guards, (void *)guard_info0);
    check_fault(AV, page, FETCH, page);
}

/* An instruction from an executable page into a guard page. [1] is the first
 * byte on the guard page, the pc the instruction, which cannot be fetched
 * whole. */
static void guard_straddle(DWORD first_prot, DWORD second_prot)
{
    BYTE *base = new_pages(2 * PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)(base + PAGE - 8);
    BYTE *insn = base + PAGE - 2;
    int r;

    memset(base, 0x90, PAGE);
    insn[0] = 0xb8; /* mov eax, imm32 */
    insn[1] = 0x27;
    memset(base + PAGE, 0, 3);
    base[PAGE + 3] = 0xc3;
    set_code(base, 2 * PAGE);
    protect(base, PAGE, first_prot);
    protect(base + PAGE, PAGE, second_prot | PAGE_GUARD);

    r = fn();
    if (guards != 1 || guard_info0 != FETCH || guard_info1 != (ULONG_PTR)(base + PAGE)
            || guard_pc != (ULONG_PTR)insn)
        FAIL("%ld guard exceptions, [0]=%p [1]=%p pc %p, wanted one at %p pc %p", guards,
             (void *)guard_info0, (void *)guard_info1, (void *)guard_pc, base + PAGE, insn);
    if (r != 0x27 || faults) FAIL("returned %#x, %ld faults", r, faults);
    r = fn();
    if (r != 0x27 || guards != 1 || faults)
        FAIL("second call returned %#x, %ld guard exceptions, %ld faults", r, guards, faults);

    if (first_prot == PAGE_EXECUTE_READWRITE)
    {
        insn[1] = 0x28;
        r = fn();
        if (r != 0x28) FAIL("a write to the first page: returned %#x", r);
    }
    if (second_prot == PAGE_EXECUTE_READWRITE)
    {
        base[PAGE] = 0x01;
        r = fn();
        if ((r & 0xff00) != 0x0100) FAIL("a write to the second page: returned %#x", r);
    }
    if (guards != 1 || faults) FAIL("after the writes: %ld guard exceptions, %ld faults", guards, faults);
}

static void guard_straddle_rx_rx(void)
{
    guard_straddle(PAGE_EXECUTE_READ, PAGE_EXECUTE_READ);
}

static void guard_straddle_rwx_rx(void)
{
    guard_straddle(PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_READ);
}

static void guard_straddle_rwx_rwx(void)
{
    guard_straddle(PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_READWRITE);
}

/* Writes that fault on a page FEX protected, with no fault for the guest */
static void trapped_writes(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;
    volatile LONG *target = (volatile LONG *)(page + 0x800);
    static const BYTE new_code[6] = {0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3};
    LONG expected = 1, desired = 2;
    const BYTE *src = new_code;
    BYTE *dst = page;
    size_t count = sizeof(new_code);
    int i;

    put_code(page, 1);
    *target = 5;
    if (fn() != 1) FAIL("first call");
    for (i = 0; i < 100; i++)
    {
        asm volatile("lock cmpxchgl %2, %1" : "+a"(expected), "+m"(*target) : "r"(desired) : "cc");
        if (expected != 5 || *target != 5) FAIL("cmpxchg: %ld, %ld", expected, *target);
        expected = 1;
        if (fn() != 1) FAIL("call after cmpxchg");
    }
    asm volatile("cld; rep movsb" : "+S"(src), "+D"(dst), "+c"(count) : : "memory", "cc");
    if (fn() != 2) FAIL("call after rep movs");
}

/* A function on a page of its own that stores 1 to the byte its argument
 * points at. *insn is the address of the store. */
static void (*store_one(BYTE **insn))(BYTE *)
{
#if defined(__x86_64__)
    /* mov byte [rcx], 1; ret */
    static const BYTE code[] = {0xc6, 0x01, 0x01, 0xc3};
    const int store = 0;
#else
    /* mov eax, [esp+4]; mov byte [eax], 1; ret */
    static const BYTE code[] = {0x8b, 0x44, 0x24, 0x04, 0xc6, 0x00, 0x01, 0xc3};
    const int store = 4;
#endif
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);

    memcpy(page, code, sizeof(code));
    protect(page, PAGE, PAGE_EXECUTE_READ);
    set_code(page, PAGE);
    *insn = page + store;
    return (void *)page;
}

/* A write to a page made RX after RWX is the guest's access violation */
static void rwx_to_rx_write(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;
    MEMORY_BASIC_INFORMATION info;
    BYTE *insn;
    void (*store)(BYTE *) = store_one(&insn);

    put_code(page, 1);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    store(page + 0x10);
    check_fault(AV, insn, 1, page + 0x10);
    if (page[0x10]) FAIL("the write went through");
    if (!VirtualQuery(page, &info, sizeof(info))) FAIL("VirtualQuery: %lu", GetLastError());
    if (info.Protect != PAGE_EXECUTE_READ) FAIL("protection %#lx after the fault", info.Protect);
    if (fn() != 1) FAIL("call after the fault");
}

/* The same with code compiled from the page before the protect, so with the
 * page trapped */
static void rwx_to_rx_write_compiled(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;
    BYTE *insn;
    void (*store)(BYTE *) = store_one(&insn);

    put_code(page, 1);
    if (fn() != 1) FAIL("first call");
    protect(page, PAGE, PAGE_EXECUTE_READ);
    store(page + 0x10);
    check_fault(AV, insn, 1, page + 0x10);
    if (page[0x10]) FAIL("the write went through");
    if (fn() != 1) FAIL("call after the fault");
}

/* Three RWX pages made RX together, with code compiled from the middle one:
 * a write to each is the guest's access violation */
static void rwx_to_rx_write_three_pages(void)
{
    BYTE *base = new_pages(3 * PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)(base + PAGE);
    BYTE *insn;
    void (*store)(BYTE *) = store_one(&insn);
    int i;

    put_code(base + PAGE, 1);
    if (fn() != 1) FAIL("first call");
    protect(base, 3 * PAGE, PAGE_EXECUTE_READ);
    for (i = 0; i < 3; i++)
    {
        BYTE *target = base + i * PAGE + 0x10;

        faults = 0;
        store(target);
        check_fault(AV, insn, 1, target);
        if (*target) FAIL("page %d: the write went through", i);
    }
    if (fn() != 1) FAIL("call after the writes");
}

/* A patch of compiled RWX code between a protect and the restore of the
 * protection it reported, which leaves the page writable */
static void rwx_patch_restore(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;
    DWORD old, tmp;

    put_code(page, 1);
    set_code(page, PAGE);
    if (fn() != 1) FAIL("first call");
    if (!VirtualProtect(page, PAGE, PAGE_EXECUTE_READWRITE, &old))
        FAIL("VirtualProtect: %lu", GetLastError());
    if (old != PAGE_EXECUTE_READWRITE) FAIL("old protection %#lx", old);
    put_code(page, 2);
    if (!VirtualProtect(page, PAGE, old, &tmp)) FAIL("VirtualProtect: %lu", GetLastError());
    if (fn() != 2) FAIL("call after the patch");
    put_code(page, 3);
    if (fn() != 3 || faults) FAIL("call after a write: %ld faults", faults);
}

/* The same with the protection VirtualQuery reported for the trapped page,
 * PAGE_EXECUTE_READWRITE as on Windows */
static void rwx_query_restore(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;
    MEMORY_BASIC_INFORMATION info;
    DWORD old;

    put_code(page, 1);
    set_code(page, PAGE);
    if (fn() != 1) FAIL("first call");
    if (!VirtualQuery(page, &info, sizeof(info))) FAIL("VirtualQuery: %lu", GetLastError());
    if (info.Protect != PAGE_EXECUTE_READWRITE) FAIL("queried protection %#lx", info.Protect);
    protect(page, PAGE, PAGE_EXECUTE_READWRITE);
    put_code(page, 2);
    if (!VirtualProtect(page, PAGE, info.Protect, &old)) FAIL("VirtualProtect: %lu", GetLastError());
    if (fn() != 2) FAIL("call after the patch");
    put_code(page, 3);
    if (fn() != 3 || faults) FAIL("call after a write: %ld faults", faults);
}

/* mov eax, 34; ret, compiled and run from an RX page, for a case to take away.
 * There is one thread, so nothing depends on timing: a call that does not fault
 * then ran code FEX kept. */
static BYTE *compiled_page(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;

    put_code(page, 34);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    set_code(page, PAGE);
    if (fn() != 34) FAIL("first call");
    return page;
}

static void call_gone_page(BYTE *page)
{
    void (*fn)(void) = (void *)page;

    fn();
    check_fault(AV, page, FETCH, page);
}

typedef LONG (WINAPI *alloc_fn)(HANDLE, void **, ULONG_PTR, SIZE_T *, ULONG, ULONG);
typedef LONG (WINAPI *free_fn)(HANDLE, void **, SIZE_T *, ULONG);
typedef LONG (WINAPI *protect_fn)(HANDLE, void **, SIZE_T *, ULONG, ULONG *);

static void *ntdll_func(const char *name)
{
    void *p = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), name);

    if (!p) FAIL("no %s", name);
    return p;
}

/* An RWX page with mov eax, 1; ret, called once, so that FEX write-protects it.
 * The out-params go at 0x800, after the code. */
static BYTE *trapped_page(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;

    put_code(page, 1);
    if (fn() != 1) FAIL("first call");
    return page;
}

static void call_again(BYTE *page)
{
    int (*fn)(void) = (void *)page;

    if (fn() != 1) FAIL("call of the trapped page");
}

static DWORD WINAPI alloc_thread(void *arg)
{
    void *p = VirtualAlloc(NULL, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);

    if (p) VirtualFree(p, 0, MEM_RELEASE);
    return !p;
}

/* A virtual memory call of another thread returns: one that faulted in the
 * syscall can leave Wine's virtual memory mutex held. */
static void check_other_thread(void)
{
    HANDLE thread = CreateThread(NULL, 0, alloc_thread, NULL, 0, NULL);
    DWORD code;

    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    if (WaitForSingleObject(thread, 5000)) FAIL("a VirtualAlloc of another thread did not return");
    if (!GetExitCodeThread(thread, &code) || code) FAIL("VirtualAlloc of another thread failed");
    CloseHandle(thread);
}

/* NtAllocateVirtualMemory and NtFreeVirtualMemory with the address and size on
 * a trapped page. On Windows the page is writable, so both succeed. */
static void trapped_alloc_free(void)
{
    alloc_fn alloc = ntdll_func("NtAllocateVirtualMemory");
    free_fn release = ntdll_func("NtFreeVirtualMemory");
    BYTE *page = trapped_page();
    void **addr = (void **)(page + 0x800);
    SIZE_T *size = (SIZE_T *)(page + 0x800 + sizeof(void *));
    MEMORY_BASIC_INFORMATION info;
    void *mem;
    LONG status;

    *addr = NULL;
    *size = 3 * PAGE;
    call_again(page);
    status = alloc(GetCurrentProcess(), addr, 0, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (status || !*addr || *size != 3 * PAGE)
        FAIL("alloc: status %#lx, %p size %#lx", status, *addr, (ULONG)*size);
    mem = *addr;
    ((volatile BYTE *)mem)[0] = 1;

    call_again(page);
    *size = 0;
    status = release(GetCurrentProcess(), addr, size, MEM_RELEASE);
    if (status || *addr != mem || *size != 3 * PAGE)
        FAIL("free: status %#lx, %p size %#lx, wanted %p", status, *addr, (ULONG)*size, mem);
    if (!VirtualQuery(mem, &info, sizeof(info)) || info.State != MEM_FREE)
        FAIL("state %#lx after the free", info.State);
    check_other_thread();
    call_again(page);
}

/* NtProtectVirtualMemory with all its out-params on a trapped page, taking the
 * code of an RX page away. The protect succeeds, as on Windows, and the code
 * then faults. VirtualProtect passes old_prot on as it is. */
static void trapped_protect(void)
{
    protect_fn protect_nt = ntdll_func("NtProtectVirtualMemory");
    BYTE *code = compiled_page();
    BYTE *page = trapped_page();
    void **addr = (void **)(page + 0x800);
    SIZE_T *size = (SIZE_T *)(page + 0x800 + sizeof(void *));
    ULONG *old = (ULONG *)(page + 0x800 + 2 * sizeof(void *));
    MEMORY_BASIC_INFORMATION info;
    LONG status;

    *addr = code;
    *size = PAGE;
    call_again(page);
    status = protect_nt(GetCurrentProcess(), addr, size, PAGE_NOACCESS, old);
    if (status || *addr != code || *size != PAGE || *old != PAGE_EXECUTE_READ)
        FAIL("status %#lx, %p size %#lx old %#lx", status, *addr, (ULONG)*size, *old);
    if (!VirtualQuery(code, &info, sizeof(info)) || info.Protect != PAGE_NOACCESS)
        FAIL("protection %#lx after the protect", info.Protect);
    call_gone_page(code);

    call_again(page);
    if (!VirtualProtect(code, PAGE, PAGE_EXECUTE_READ, (DWORD *)old)) FAIL("VirtualProtect: %lu", GetLastError());
    if (*old != PAGE_NOACCESS) FAIL("old protection %#lx", *old);
    check_other_thread();
    call_again(page);
}

static void check_region(BYTE *addr, BYTE *base, SIZE_T size, DWORD prot)
{
    MEMORY_BASIC_INFORMATION info;

    if (!VirtualQuery(addr, &info, sizeof(info))) FAIL("VirtualQuery: %lu", GetLastError());
    if (info.BaseAddress != base || info.RegionSize != size || info.Protect != prot || info.State != MEM_COMMIT)
        FAIL("at %p: base %p size %#lx protection %#lx state %#lx, wanted %p %#lx %#lx", addr, info.BaseAddress,
             (ULONG)info.RegionSize, info.Protect, info.State, base, (ULONG)size, prot);
}

/* VirtualQuery of RWX pages that FEX traps, between one it untrapped and one
 * the guest made RX. Windows reports one RWX region before the RX one. The last
 * query puts its result on a trapped page. */
static void trapped_query(void)
{
    BYTE *base = new_pages(4 * PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)base;
    MEMORY_BASIC_INFORMATION *info = (MEMORY_BASIC_INFORMATION *)(base + 0x800);

    protect(base + 3 * PAGE, PAGE, PAGE_EXECUTE_READ);
    put_code(base, 1);
    if (fn() != 1) FAIL("first call");
    base[2 * PAGE] = 1;

    check_region(base, base, 3 * PAGE, PAGE_EXECUTE_READWRITE);
    check_region(base + PAGE, base + PAGE, 2 * PAGE, PAGE_EXECUTE_READWRITE);
    check_region(base + 2 * PAGE, base + 2 * PAGE, PAGE, PAGE_EXECUTE_READWRITE);
    check_region(base + 3 * PAGE, base + 3 * PAGE, PAGE, PAGE_EXECUTE_READ);

    if (fn() != 1) FAIL("second call");
    if (!VirtualQuery(base, info, sizeof(*info))) FAIL("VirtualQuery into the page: %lu", GetLastError());
    if (info->Protect != PAGE_EXECUTE_READWRITE || info->RegionSize != 3 * PAGE)
        FAIL("into the page: protection %#lx size %#lx", info->Protect, (ULONG)info->RegionSize);
    check_other_thread();
}

/* The same with no page untrapped, between pages the guest made RX before the
 * code ran. Wine can then report the trapped pages and the RX ones as one
 * region. */
static void trapped_query_rx_neighbours(void)
{
    BYTE *base = new_pages(5 * PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)(base + PAGE);

    protect(base, PAGE, PAGE_EXECUTE_READ);
    protect(base + 4 * PAGE, PAGE, PAGE_EXECUTE_READ);
    put_code(base + PAGE, 1);
    if (fn() != 1) FAIL("first call");

    check_region(base, base, PAGE, PAGE_EXECUTE_READ);
    check_region(base + PAGE, base + PAGE, 3 * PAGE, PAGE_EXECUTE_READWRITE);
    check_region(base + 3 * PAGE, base + 3 * PAGE, PAGE, PAGE_EXECUTE_READWRITE);
    check_region(base + 4 * PAGE, base + 4 * PAGE, PAGE, PAGE_EXECUTE_READ);
}

/* WriteProcessMemory into a trapped page of this process. The query reports it
 * writable, as on Windows, so kernelbase writes without a protect, and the
 * wineserver's write has to get through FEX's trap. The code it wrote runs. */
static void trapped_write_self(void)
{
    static const BYTE new_code[6] = {0xb8, 0x02, 0x00, 0x00, 0x00, 0xc3};
    BYTE *page = trapped_page();
    int (*fn)(void) = (void *)page;
    SIZE_T written = 0;

    call_again(page);
    if (!WriteProcessMemory(GetCurrentProcess(), page, new_code, sizeof(new_code), &written))
        FAIL("WriteProcessMemory: %lu", GetLastError());
    if (written != sizeof(new_code)) FAIL("%lu bytes written", (ULONG)written);
    if (fn() != 2) FAIL("call after the write");
    page[0x800] = 1;
    if (fn() != 2 || faults) FAIL("call after a write of the guest: %ld faults", faults);
}

/* The same on a copy-on-write view of a section, where Wine refuses
 * PAGE_EXECUTE_READWRITE and FEX makes the page writable with
 * PAGE_EXECUTE_WRITECOPY */
static void trapped_write_self_cow(void)
{
    static const BYTE new_code[6] = {0xb8, 0x05, 0x00, 0x00, 0x00, 0xc3};
    HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, PAGE, NULL);
    BYTE *view = section ? MapViewOfFile(section, FILE_MAP_COPY | FILE_MAP_EXECUTE, 0, 0, PAGE) : NULL;
    int (*fn)(void) = (void *)view;
    SIZE_T written = 0;

    if (!view) FAIL("MapViewOfFile: %lu", GetLastError());
    put_code(view, 1);
    if (fn() != 1) FAIL("first call");
    if (fn() != 1) FAIL("second call");
    if (!WriteProcessMemory(GetCurrentProcess(), view, new_code, sizeof(new_code), &written))
        FAIL("WriteProcessMemory: %lu", GetLastError());
    if (written != sizeof(new_code)) FAIL("%lu bytes written", (ULONG)written);
    if (fn() != 5) FAIL("call after the write");
}

/* The child of the cases that change this process from another one, this
 * program run as "<mode> <pid> <address>". It opens this process with the
 * rights Windows asks for the call it makes, which do not let Wine read the
 * handle of FEX's cross-process work list out of this process or duplicate it.
 * wpm_child writes a byte of data, smc_child writes mov eax, 3; ret and flushes
 * the instruction cache, rx_child protects the page PAGE_EXECUTE_READ, and
 * rw_child protects it PAGE_READWRITE, writes mov eax, 3; ret and gives the
 * page back the protection the first protect reported, as a patcher does.
 * rw2_child then does it again with mov eax, 6; ret, and between its second
 * protect and its write waits for this process, see
 * cross_process_restore_twice. denied_child opens this process with
 * PROCESS_QUERY_LIMITED_INFORMATION alone, for which the wineserver must
 * refuse the section of the work list. section_child opens no process: it
 * opens this process's named section fex-smoke-section-<pid>, maps a view of
 * its own and writes mov eax, 3; ret at the offset passed as the address.
 * writer_child maps the same view, closes the section, and then, each time this
 * process sets the event fex-smoke-go-<pid>, writes that code and unmaps the
 * view. It sets fex-smoke-done-<pid> after each of the three steps.
 * suspend_child gets the address of this process's struct suspended: it suspends
 * the thread named there, writes mov eax, want; ret to its function, flushes it,
 * resumes the thread and sets done.
 * flood_child works in rounds, each started with fex-smoke-go-<pid>: it queues
 * FLOOD_FLUSHES flushes of the memory after the page, writes mov eax, the
 * number of the round; ret to the page and sets fex-smoke-ready-<pid>.
 * sender_child connects to the pipe fex-smoke-poll-<pid> and to the port of the
 * loopback address passed as the address. Each time this process sets
 * fex-smoke-go-<pid>, it waits a little and then sends mov eax, 2; ret, first
 * POLL_ROUNDS times through the pipe and then as often through the socket.
 * Returns the exit code. */
static struct suspended
{
    BYTE *fn;
    DWORD tid;
    volatile LONG want, value, seen, calls, stop, done;
} suspended;

/* What the trapped_read cases read */
#define TRAPPED_READ_SIZE 64

static int other_child(int argc, char **argv)
{
    static const BYTE value = 0x5a, code[6] = {0xb8, 0x03, 0x00, 0x00, 0x00, 0xc3};
    static const BYTE code2[6] = {0xb8, 0x06, 0x00, 0x00, 0x00, 0xc3};
    HANDLE process, ready, popped;
    char name[64];
    SIZE_T written = 0;
    DWORD pid, old, tmp;
    void *addr;

    if (argc != 4) return 2;
    pid = strtoul(argv[2], NULL, 10);
    addr = (void *)(ULONG_PTR)strtoull(argv[3], NULL, 16);
    if (!strcmp(argv[1], "denied_child"))
    {
#ifdef __x86_64__
        /* ProcessWineCrossProcessWorkSection, which wow64 has no thunk for */
        LONG (WINAPI *query)(HANDLE, ULONG, void *, ULONG, ULONG *) = ntdll_func("NtQueryInformationProcess");
        HANDLE section = 0;
        LONG status;

        if (!(process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid))) return 3;
        status = query(process, 1003, &section, sizeof(section), NULL);
        if (status != (LONG)0xc0000022 || section) return 4;
#endif
        return 0;
    }
    if (!strcmp(argv[1], "rx_child"))
    {
        if (!(process = OpenProcess(PROCESS_VM_OPERATION, FALSE, pid))) return 3;
        return VirtualProtectEx(process, addr, PAGE, PAGE_EXECUTE_READ, &old) ? 0 : 4;
    }
    if (!strcmp(argv[1], "section_child"))
    {
        /* addr is the offset of the code in the section */
        HANDLE section;
        BYTE *view;

        snprintf(name, sizeof(name), "fex-smoke-section-%lu", pid);
        if (!(section = OpenFileMappingA(FILE_MAP_WRITE, FALSE, name))) return 3;
        if (!(view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0))) return 4;
        memcpy(view + (ULONG_PTR)addr, code, sizeof(code));
        return 0;
    }
    if (!strcmp(argv[1], "writer_child"))
    {
        HANDLE section, go_event, done_event;
        BYTE *view;

        snprintf(name, sizeof(name), "fex-smoke-section-%lu", pid);
        if (!(section = OpenFileMappingA(FILE_MAP_WRITE, FALSE, name))) return 3;
        if (!(view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0))) return 4;
        CloseHandle(section);
        snprintf(name, sizeof(name), "fex-smoke-go-%lu", pid);
        if (!(go_event = OpenEventA(SYNCHRONIZE, FALSE, name))) return 5;
        snprintf(name, sizeof(name), "fex-smoke-done-%lu", pid);
        if (!(done_event = OpenEventA(EVENT_MODIFY_STATE, FALSE, name))) return 5;
        SetEvent(done_event);
        if (WaitForSingleObject(go_event, 20000)) return 6;
        memcpy(view + (ULONG_PTR)addr, code, sizeof(code));
        SetEvent(done_event);
        if (WaitForSingleObject(go_event, 20000)) return 7;
        if (!UnmapViewOfFile(view)) return 8;
        SetEvent(done_event);
        return 0;
    }
    if (!strcmp(argv[1], "sender_child"))
    {
        struct sockaddr_in to = {0};
        HANDLE go_event, pipe;
        BYTE data[TRAPPED_READ_SIZE];
        SOCKET sock;
        WSADATA wsa;
        int i;

        memset(data, 0x5a, sizeof(data));
        put_code(data, 2);
        snprintf(name, sizeof(name), "fex-smoke-go-%lu", pid);
        if (!(go_event = OpenEventA(SYNCHRONIZE, FALSE, name))) return 3;
        snprintf(name, sizeof(name), "\\\\.\\pipe\\fex-smoke-poll-%lu", pid);
        pipe = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (pipe == INVALID_HANDLE_VALUE) return 4;
        if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 5;
        sock = socket(AF_INET, SOCK_STREAM, 0);
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        to.sin_port = (USHORT)(ULONG_PTR)addr;
        if (connect(sock, (struct sockaddr *)&to, sizeof(to))) return 6;
        for (i = 0; i < 2 * POLL_ROUNDS; i++)
        {
            if (WaitForSingleObject(go_event, 20000)) return 7;
            Sleep(POLL_SEND_MS);
            if (i >= POLL_ROUNDS)
            {
                if (send(sock, (char *)data, sizeof(data), 0) != sizeof(data)) return 8;
            }
            else if (!WriteFile(pipe, data, sizeof(data), &old, NULL)) return 9;
        }
        return 0;
    }
    /* kernelbase's WriteProcessMemory also queries the page */
    process = OpenProcess(PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!process) return 3;
    if (!strcmp(argv[1], "rw_child") || !strcmp(argv[1], "rw2_child"))
    {
        if (!VirtualProtectEx(process, addr, PAGE, PAGE_READWRITE, &old)) return 4;
        if (!WriteProcessMemory(process, addr, code, sizeof(code), &written) || written != sizeof(code)) return 5;
        if (!VirtualProtectEx(process, addr, PAGE, old, &tmp)) return 6;
        if (!strcmp(argv[1], "rw_child")) return 0;
        snprintf(name, sizeof(name), "fex-smoke-ready-%lu", pid);
        if (!(ready = OpenEventA(EVENT_MODIFY_STATE, FALSE, name))) return 7;
        snprintf(name, sizeof(name), "fex-smoke-popped-%lu", pid);
        if (!(popped = OpenEventA(SYNCHRONIZE, FALSE, name))) return 7;
        if (!VirtualProtectEx(process, addr, PAGE, PAGE_READWRITE, &old)) return 4;
        SetEvent(ready);
        if (WaitForSingleObject(popped, 20000)) return 8;
        if (!WriteProcessMemory(process, addr, code2, sizeof(code2), &written) || written != sizeof(code2)) return 5;
        return VirtualProtectEx(process, addr, PAGE, old, &tmp) ? 0 : 6;
    }
    if (!strcmp(argv[1], "suspend_child"))
    {
        CONTEXT context = {.ContextFlags = CONTEXT_CONTROL};
        BYTE new_code[6] = {0xb8, 0, 0, 0, 0, 0xc3};
        struct suspended s;
        LONG done = 1;
        HANDLE thread;

        CloseHandle(process);
        process = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION, FALSE, pid);
        if (!process || !ReadProcessMemory(process, addr, &s, sizeof(s), NULL)) return 4;
        if (!(thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, s.tid))) return 5;
        /* The thread has only stopped for sure once its context is there */
        if (SuspendThread(thread) == (DWORD)-1 || !GetThreadContext(thread, &context)) return 6;
        memcpy(new_code + 1, (const void *)&s.want, 4);
        if (!WriteProcessMemory(process, s.fn, new_code, sizeof(new_code), &written) || written != sizeof(new_code)) return 7;
        if (!FlushInstructionCache(process, s.fn, sizeof(new_code))) return 8;
        if (ResumeThread(thread) == (DWORD)-1) return 9;
        return WriteProcessMemory(process, (BYTE *)addr + offsetof(struct suspended, done), &done, sizeof(done), &written) ? 0 : 10;
    }
    if (!strcmp(argv[1], "flood_child"))
    {
        HANDLE go_event;
        BYTE flood_code[6];
        int i, round;

        snprintf(name, sizeof(name), "fex-smoke-go-%lu", pid);
        if (!(go_event = OpenEventA(SYNCHRONIZE, FALSE, name))) return 7;
        snprintf(name, sizeof(name), "fex-smoke-ready-%lu", pid);
        if (!(ready = OpenEventA(EVENT_MODIFY_STATE, FALSE, name))) return 7;
        for (round = 1; round <= FLOOD_ROUNDS; round++)
        {
            if (WaitForSingleObject(go_event, 20000)) return 8;
            for (i = 0; i < FLOOD_FLUSHES; i++)
                if (!FlushInstructionCache(process, (BYTE *)addr + PAGE, FLOOD_SIZE)) return 5;
            put_code(flood_code, round);
            if (!WriteProcessMemory(process, addr, flood_code, sizeof(flood_code), &written)
                    || written != sizeof(flood_code)) return 4;
            if (!FlushInstructionCache(process, addr, sizeof(flood_code))) return 5;
            SetEvent(ready);
        }
        return 0;
    }
    if (!strcmp(argv[1], "smc_child"))
    {
        if (!WriteProcessMemory(process, addr, code, sizeof(code), &written) || written != sizeof(code)) return 4;
        return FlushInstructionCache(process, addr, sizeof(code)) ? 0 : 5;
    }
    if (!WriteProcessMemory(process, addr, &value, 1, &written)) return 4;
    return written == 1 ? 0 : 5;
}

/* Starts other_child on the address */
static HANDLE start_child(const char *mode, void *addr)
{
    char path[MAX_PATH], cmdline[MAX_PATH + 64];
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;

    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileName: %lu", GetLastError());
    snprintf(cmdline, sizeof(cmdline), "\"%s\" %s %lu %p", path, mode, GetCurrentProcessId(), addr);
    if (!CreateProcessA(path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcess: %lu", GetLastError());
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

static void end_child(const char *mode, HANDLE process)
{
    DWORD code;

    if (WaitForSingleObject(process, 20000)) FAIL("the %s did not end", mode);
    if (!GetExitCodeProcess(process, &code) || code) FAIL("the %s exited with %lu", mode, code);
    CloseHandle(process);
}

/* Runs other_child on the address and waits for it. This process compiles
 * nothing meanwhile. */
static void run_child(const char *mode, void *addr)
{
    end_child(mode, start_child(mode, addr));
}

/* Code compiled now has FEX process the work other processes queued first */
static void compile_new_code(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    int (*fn)(void) = (void *)page;

    put_code(page, 4);
    if (fn() != 4) FAIL("call of new code");
}

/* The same from another process, with wpm_child. Its query of this process
 * reports FEX's trap, so kernelbase makes the page RWX, writes and restores RX,
 * which FEX takes for queued protects. On Windows the page stays RWX, so this
 * process's own write after it must not fault. */
static void trapped_write_other(void)
{
    BYTE *page = trapped_page();
    int (*fn)(void) = (void *)page;

    call_again(page);
    run_child("wpm_child", page + 0x10);
    compile_new_code();
    if (page[0x10] != 0x5a) FAIL("byte %#x after the child's write", page[0x10]);
    page[0x800] = 1;
    if (fn() != 1 || faults) FAIL("call after a write of the guest: %ld faults", faults);
}

/* Code on a trapped page that smc_child replaces. This process runs the new
 * code, as on Windows once WriteProcessMemory and FlushInstructionCache have
 * returned. denied_child then checks the rights the work list needs. */
static void cross_process_smc(void)
{
    BYTE *page = trapped_page();
    int (*fn)(void) = (void *)page;
    int r;

    call_again(page);
    run_child("smc_child", page);
    compile_new_code();
    if (page[1] != 3) FAIL("byte %#x after the child's write", page[1]);
    if ((r = fn()) != 3) FAIL("the call after the child's write returned %d, wanted 3", r);
    run_child("denied_child", page);
}

/* The same without anything compiled between the child's write and the call:
 * the thread only waits for the child. From the second round on, all of this
 * loop's own code is compiled. */
static void cross_process_smc_wait(void)
{
    int i, r;

    for (i = 0; i < 4; i++)
    {
        BYTE *page = trapped_page();
        int (*fn)(void) = (void *)page;

        call_again(page);
        run_child("smc_child", page);
        if ((r = fn()) != 3) FAIL("round %d: the call after the wait returned %d, wanted 3", i, r);
    }
}

static DWORD WINAPI suspended_caller(void *arg)
{
    while (!suspended.stop)
    {
        suspended.value = ((int (*)(void))(void *)suspended.fn)();
        suspended.calls++;
    }
    return 0;
}

/* Waits until done is set and then until value is want, each for that many ticks
 * of the time stamp counter. Returns 1, or 0 or -1 if the one or the other did not
 * happen. Makes no system call. */
static int __attribute__((noinline)) suspended_watch(LONG want, ULONGLONG done_ticks, ULONGLONG ticks)
{
    ULONGLONG start = __rdtsc();

    while (!suspended.done)
        if (__rdtsc() - start > done_ticks) return -1;
    start = __rdtsc();
    while (suspended.value != want)
        if (__rdtsc() - start > ticks)
        {
            suspended.seen = suspended.value; /* what follows can drop the old code */
            return 0;
        }
    return 1;
}

/* A thread that makes no system call runs a function that suspend_child replaces
 * while it has the thread suspended. As on Windows, the thread runs the new code
 * once it goes on. This thread makes no system call and compiles nothing between
 * the child's write and its look at the thread, as either has FEX drop the old
 * code for all threads. So the function that looks runs before on all its ways. */
static void cross_process_smc_suspend(void)
{
    HANDLE thread, child;
    ULONGLONG second;
    int round, r;
    LONG calls;

    second = __rdtsc();
    Sleep(100);
    second = (__rdtsc() - second) * 10;
    memset(&suspended, 0, sizeof(suspended));
    suspended.fn = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    put_code(suspended.fn, 100);
    r = suspended_watch(1, second / 1000, second / 1000);
    suspended.done = 1;
    r += suspended_watch(1, second / 1000, second / 1000) + suspended_watch(0, second / 1000, second / 1000);
    if (r) FAIL("the watch returned %d in all", r);
    if (!(thread = CreateThread(NULL, 0, suspended_caller, NULL, 0, &suspended.tid))) FAIL("CreateThread: %lu", GetLastError());
    for (round = 1; round <= SMC_SUSPEND_ROUNDS; round++)
    {
        suspended.want = 100 + round;
        suspended.done = 0;
        for (calls = suspended.calls; suspended.calls - calls < 1000;) Sleep(1);
        child = start_child("suspend_child", &suspended);
        r = suspended_watch(100 + round, 20 * second, 2 * second);
        if (r < 0) FAIL("round %d: the suspend_child did not write", round);
        if (!r) FAIL("round %d: the thread still runs the old code, %ld, wanted %d", round, suspended.seen, 100 + round);
        end_child("suspend_child", child);
    }
    suspended.stop = 1;
    if (WaitForSingleObject(thread, 10000)) FAIL("the thread hangs");
    CloseHandle(thread);
}

static struct
{
    HANDLE ready, called, next;
    int (*fn)(void);
    int result;
} flood;

static DWORD WINAPI flood_caller(void *arg)
{
    int round;

    for (round = 1; round <= FLOOD_ROUNDS; round++)
    {
        WaitForSingleObject(flood.ready, 20000);
        flood.result = flood.fn();
        SetEvent(flood.called);
        WaitForSingleObject(flood.next, 20000);
    }
    return 0;
}

/* Two threads wait for flood_child's write and then call the code. The first
 * one takes all the queued work, of which the write is the last, and is busy
 * with it for a while. The other one finds nothing queued and must not run the
 * old code meanwhile. */
static void cross_process_smc_threads(void)
{
    BYTE *page = new_pages(PAGE + FLOOD_SIZE, PAGE_EXECUTE_READWRITE);
    HANDLE go_event, thread, child;
    int round, r, old = 0;
    char name[64];

    snprintf(name, sizeof(name), "fex-smoke-go-%lu", GetCurrentProcessId());
    if (!(go_event = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-ready-%lu", GetCurrentProcessId());
    if (!(flood.ready = CreateEventA(NULL, TRUE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    ResetEvent(flood.ready);
    flood.called = CreateEventA(NULL, FALSE, FALSE, NULL);
    flood.next = CreateEventA(NULL, FALSE, FALSE, NULL);
    flood.fn = (void *)page;
    put_code(page, 0);
    put_code(page + PAGE, 1);
    call_again(page + PAGE);
    if (!(thread = CreateThread(NULL, 0, flood_caller, NULL, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    child = start_child("flood_child", page);
    for (round = 1; round <= FLOOD_ROUNDS; round++)
    {
        if ((r = flood.fn()) != round - 1) FAIL("round %d: %d before the write", round, r);
        SetEvent(go_event);
        if (WaitForSingleObject(flood.ready, 20000)) FAIL("round %d: the flood_child did not write", round);
        r = flood.fn();
        if (WaitForSingleObject(flood.called, 20000)) FAIL("round %d: the other thread hangs", round);
        old += r != round || flood.result != round;
        ResetEvent(flood.ready);
        SetEvent(flood.next);
    }
    WaitForSingleObject(thread, 20000);
    end_child("flood_child", child);
    CloseHandle(thread);
    CloseHandle(go_event);
    CloseHandle(flood.ready);
    CloseHandle(flood.called);
    CloseHandle(flood.next);
    if (old) FAIL("a thread ran the old code in %d of %d rounds", old, FLOOD_ROUNDS);
}

/* A trapped page that rw_child patches through PAGE_READWRITE and gives back
 * the trap's PAGE_EXECUTE_READ, which its protect reported. On Windows that
 * protect reported PAGE_EXECUTE_READWRITE, so this process's own write
 * afterwards must not fault, and the new code runs. */
static void cross_process_restore(void)
{
    BYTE *page = trapped_page();
    int (*fn)(void) = (void *)page;
    int r;

    call_again(page);
    run_child("rw_child", page);
    compile_new_code();
    page[0x800] = 1;
    if ((r = fn()) != 3 || faults) FAIL("the call after the patch returned %d, wanted 3, %ld faults", r, faults);
}

/* The same patch twice, with rw2_child, which waits after its second protect
 * to PAGE_READWRITE until this process has compiled new code, which processes
 * the work queued so far: the first restore then runs while the page is
 * writable on the host, and the second restore must still give the page
 * back. */
static void cross_process_restore_twice(void)
{
    BYTE *page = trapped_page();
    int (*fn)(void) = (void *)page;
    HANDLE ready, popped, child;
    char name[64];
    int r;

    snprintf(name, sizeof(name), "fex-smoke-ready-%lu", GetCurrentProcessId());
    if (!(ready = CreateEventA(NULL, TRUE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-popped-%lu", GetCurrentProcessId());
    if (!(popped = CreateEventA(NULL, TRUE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    call_again(page);
    child = start_child("rw2_child", page);
    if (WaitForSingleObject(ready, 20000)) FAIL("the rw2_child did not get to its second patch");
    compile_new_code();
    SetEvent(popped);
    end_child("rw2_child", child);
    compile_new_code();
    page[0x800] = 1;
    if ((r = fn()) != 6 || faults) FAIL("the call after the patches returned %d, wanted 6, %ld faults", r, faults);
    CloseHandle(ready);
    CloseHandle(popped);
}

/* An RWX page that rx_child makes PAGE_EXECUTE_READ, first with no code
 * compiled from it, then trapped. A write of this process to it is then the
 * access violation, as on Windows. */
static void cross_process_rx(void)
{
    BYTE *insn;
    void (*store)(BYTE *) = store_one(&insn);
    int trapped;

    for (trapped = 0; trapped < 2; trapped++)
    {
        const char *what = trapped ? "trapped" : "not trapped";
        BYTE *page = trapped ? trapped_page() : new_pages(PAGE, PAGE_EXECUTE_READWRITE);
        int (*fn)(void) = (void *)page;

        if (!trapped) put_code(page, 1);
        run_child("rx_child", page);
        compile_new_code();
        faults = 0;
        store(page + 0x10);
        if (faults != 1 || fault_code != AV || fault_pc != (ULONG_PTR)insn || fault_info0 != 1
                || fault_info1 != (ULONG_PTR)(page + 0x10))
            FAIL("%s: %ld faults, code %#lx pc %p [0]=%p [1]=%p, wanted one write fault at %p", what, faults,
                 fault_code, (void *)fault_pc, (void *)fault_info0, (void *)fault_info1, page + 0x10);
        if (page[0x10]) FAIL("%s: the write went through", what);
        if (fn() != 1) FAIL("%s: call after the fault", what);
    }
}

typedef LONG (WINAPI *read_fn)(HANDLE, const void *, void *, SIZE_T, SIZE_T *);
typedef LONG (WINAPI *query_system_fn)(ULONG, void *, ULONG, ULONG *);

/* NtReadVirtualMemory and NtQuerySystemInformation(SystemTimeOfDayInformation)
 * with their buffer on a trapped page, which is writable on Windows, so both
 * succeed. Each call has the page trapped again before it. */
static void trapped_syscall_buffer(void)
{
    static const char data[16] = "read into code";
    read_fn read_nt = ntdll_func("NtReadVirtualMemory");
    query_system_fn query_nt = ntdll_func("NtQuerySystemInformation");
    BYTE *page = trapped_page();
    LARGE_INTEGER *times = (LARGE_INTEGER *)(page + 0x800);
    ULARGE_INTEGER now;
    FILETIME ft;
    SIZE_T done = 0;
    LONG status;

    call_again(page);
    status = read_nt(GetCurrentProcess(), data, page + 0x800, sizeof(data), &done);
    if (status || done != sizeof(data) || memcmp(page + 0x800, data, sizeof(data)))
        FAIL("NtReadVirtualMemory: status %#lx, %lu bytes", status, (ULONG)done);

    GetSystemTimeAsFileTime(&ft);
    now.LowPart = ft.dwLowDateTime;
    now.HighPart = ft.dwHighDateTime;
    call_again(page);
    /* SystemTimeOfDayInformation: boot time, system time, time zone bias, id */
    status = query_nt(3, times, 4 * sizeof(*times), NULL);
    if (status) FAIL("NtQuerySystemInformation: status %#lx", status);
    if ((ULONGLONG)times[1].QuadPart < now.QuadPart)
        FAIL("system time %#llx, before %#llx", (ULONGLONG)times[1].QuadPart, now.QuadPart);
    call_again(page);
}

/* The kernel or Wine's unix side writes the buffer of these calls, where FEX
 * sees no fault. On Windows a page that code ran from is writable for them, and
 * the code they write runs. */
static void check_read(const char *what, BYTE *page, DWORD offset, BOOL ret, DWORD done, const BYTE *data)
{
    DWORD err = GetLastError();
    int (*fn)(void) = (void *)page;
    int r;

    if (!ret || done != TRAPPED_READ_SIZE) FAIL("%s at %#lx: %d, %lu bytes, error %lu", what, offset, ret, done, err);
    if (memcmp(page + offset, data, TRAPPED_READ_SIZE)) FAIL("%s at %#lx: wrong data", what, offset);
    if ((r = fn()) != (offset ? 1 : 2)) FAIL("%s at %#lx: the call after it returned %d", what, offset, r);
}

static DWORD WINAPI late_sender(void *arg)
{
    BYTE data[TRAPPED_READ_SIZE];

    memset(data, 0x5a, sizeof(data));
    put_code(data, 2);
    Sleep(50);
    send((SOCKET)(ULONG_PTR)arg, (char *)data, sizeof(data), 0);
    return 0;
}

static void trapped_read(void)
{
    static const DWORD offsets[] = {0x800, 0};
    BYTE data[TRAPPED_READ_SIZE], *page;
    char path[MAX_PATH], name[64];
    struct sockaddr_in addr = {0};
    int i, len = sizeof(addr), ret;
    HANDLE file, ofile, rd, wr, thread;
    SOCKET listener, client, server;
    OVERLAPPED ov;
    WSADATA wsa;
    DWORD done;

    memset(data, 0x5a, sizeof(data));
    put_code(data, 2);
    if (!GetTempPathA(sizeof(path) - 32, path)) FAIL("GetTempPath: %lu", GetLastError());
    snprintf(path + strlen(path), 32, "fex-smoke-%lu.tmp", GetCurrentProcessId());
    file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());
    if (!WriteFile(file, data, sizeof(data), &done, NULL)) FAIL("WriteFile: %lu", GetLastError());
    ofile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (ofile == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());

    snprintf(name, sizeof(name), "\\\\.\\pipe\\fex-smoke-%lu", GetCurrentProcessId());
    rd = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 1, 4096, 4096, 0, NULL);
    if (rd == INVALID_HANDLE_VALUE) FAIL("CreateNamedPipe: %lu", GetLastError());
    wr = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (wr == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());

    if ((ret = WSAStartup(MAKEWORD(2, 2), &wsa))) FAIL("WSAStartup: %d", ret);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    client = socket(AF_INET, SOCK_STREAM, 0);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) || getsockname(listener, (struct sockaddr *)&addr, &len)
            || listen(listener, 1) || connect(client, (struct sockaddr *)&addr, sizeof(addr)))
        FAIL("loopback connection: %d", WSAGetLastError());
    if ((server = accept(listener, NULL, NULL)) == INVALID_SOCKET) FAIL("accept: %d", WSAGetLastError());

    for (i = 0; i < 2; i++)
    {
        const DWORD offset = offsets[i];

        page = trapped_page();
        SetFilePointer(file, 0, NULL, FILE_BEGIN);
        done = 0;
        ret = ReadFile(file, page + offset, sizeof(data), &done, NULL);
        check_read("ReadFile", page, offset, ret, done, data);

        page = trapped_page();
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        done = 0;
        ret = ReadFile(ofile, page + offset, sizeof(data), NULL, &ov) || GetLastError() == ERROR_IO_PENDING;
        if (ret) ret = GetOverlappedResult(ofile, &ov, &done, TRUE);
        check_read("overlapped ReadFile", page, offset, ret, done, data);

        /* The read waits when the page is trapped */
        page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
        put_code(page, 1);
        ResetEvent(ov.hEvent);
        if (ReadFile(rd, page + offset, sizeof(data), NULL, &ov) || GetLastError() != ERROR_IO_PENDING)
            FAIL("the pipe read did not wait: %lu", GetLastError());
        call_again(page);
        if (!WriteFile(wr, data, sizeof(data), &done, NULL)) FAIL("WriteFile: %lu", GetLastError());
        done = 0;
        ret = GetOverlappedResult(rd, &ov, &done, TRUE);
        check_read("pipe read", page, offset, ret, done, data);

        page = trapped_page();
        if (send(client, (char *)data, sizeof(data), 0) != sizeof(data)) FAIL("send: %d", WSAGetLastError());
        ret = recv(server, (char *)page + offset, sizeof(data), 0);
        check_read("recv", page, offset, ret >= 0, ret, data);

        /* The page is trapped, and the receive waits */
        page = trapped_page();
        if (!(thread = CreateThread(NULL, 0, late_sender, (void *)(ULONG_PTR)client, 0, NULL)))
            FAIL("CreateThread: %lu", GetLastError());
        ret = recv(server, (char *)page + offset, sizeof(data), 0);
        check_read("recv that waits", page, offset, ret >= 0, ret, data);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);

        /* The receive waits when the page is trapped, and starts in a page that isn't */
        {
            BYTE head[16], message[sizeof(head) + sizeof(data)];
            WSABUF bufs[2] = {{sizeof(head), (char *)head}, {sizeof(data), NULL}};
            DWORD flags = 0;

            page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
            put_code(page, 1);
            bufs[1].buf = (char *)page + offset;
            ResetEvent(ov.hEvent);
            if (!WSARecv(server, bufs, 2, NULL, &flags, &ov, NULL) || WSAGetLastError() != WSA_IO_PENDING)
                FAIL("the overlapped receive did not wait: %d", WSAGetLastError());
            call_again(page);
            memset(message, 0x33, sizeof(head));
            memcpy(message + sizeof(head), data, sizeof(data));
            if (send(client, (char *)message, sizeof(message), 0) != sizeof(message)) FAIL("send: %d", WSAGetLastError());
            done = 0;
            ret = WSAGetOverlappedResult(server, &ov, &done, TRUE, &flags);
            check_read("overlapped WSARecv", page, offset, ret, done - sizeof(head), data);
            if (memcmp(head, message, sizeof(head))) FAIL("overlapped WSARecv: wrong data in the first buffer");
        }
        CloseHandle(ov.hEvent);
    }

    /* A receive that starts before the trapped page. The data must not be lost
     * when the kernel can write the first page only. */
    {
        BYTE *pages = new_pages(8 * PAGE, PAGE_EXECUTE_READWRITE);
        BYTE *big = new_pages(8 * PAGE, PAGE_READWRITE);
        int total = 0, sent = 7 * PAGE;

        for (i = 0; i < sent; i++) big[i] = i * 7 + (i >> 8);
        put_code(pages + 6 * PAGE, 1);
        call_again(pages + 6 * PAGE);
        if (send(client, (char *)big, sent, 0) != sent) FAIL("send: %d", WSAGetLastError());
        while (total < sent)
        {
            ret = recv(server, (char *)pages + PAGE / 2 + total, sent - total, 0);
            if (ret <= 0) FAIL("recv over a trapped page: %d after %d bytes, error %d", ret, total, WSAGetLastError());
            total += ret;
        }
        if (memcmp(pages + PAGE / 2, big, sent)) FAIL("recv over a trapped page: wrong data");
    }
    closesocket(server);
    closesocket(client);
    closesocket(listener);
    CloseHandle(wr);
    CloseHandle(rd);
    CloseHandle(ofile);
    CloseHandle(file);
}

enum serialize
{
    SERIALIZE_NONE,
    SERIALIZE_CPUID,
    SERIALIZE_IRET,
    SERIALIZE_SERIALIZE,
};

static const char *const serialize_names[] = {"nothing", "CPUID", "IRET", "SERIALIZE"};
extern void iret_to(ULONG_PTR cs) __asm__("iret_to");
static ULONG_PTR current_cs(void);

static void guest_cpuid(unsigned int leaf, unsigned int regs[4])
{
    asm volatile("cpuid" : "=a"(regs[0]), "=b"(regs[1]), "=c"(regs[2]), "=d"(regs[3]) : "a"(leaf), "c"(0) : "memory");
}

/* Waits in memory for the end of the read, executes the serializing instruction
 * and then runs the code it has read. Makes no system call. Returns -1 after
 * that many ticks of the time stamp counter. */
static int __attribute__((noinline)) poll_and_call(volatile OVERLAPPED *ov, int (*fn)(void), ULONGLONG ticks,
                                                   enum serialize how)
{
    ULONGLONG start = __rdtsc();
    unsigned int regs[4];

    while (ov->Internal == STATUS_PENDING)
        if (__rdtsc() - start > ticks) return -1;
    if (how == SERIALIZE_CPUID) guest_cpuid(0, regs);
    else if (how == SERIALIZE_IRET) iret_to(current_cs());
    else if (how == SERIALIZE_SERIALIZE) asm volatile(".byte 0x0f, 0x01, 0xe8" ::: "memory");
    return fn();
}

static struct
{
    HANDLE file, start, started;
    SOCKET sock;
    BYTE *page;
    OVERLAPPED ov;
    int ret;
} poll_read;

static void start_poll_read(void)
{
    WSABUF buf = {TRAPPED_READ_SIZE, (char *)poll_read.page};
    DWORD flags = 0;

    if (poll_read.file) poll_read.ret = ReadFile(poll_read.file, poll_read.page, TRAPPED_READ_SIZE, NULL, &poll_read.ov)
            || GetLastError() == ERROR_IO_PENDING;
    else poll_read.ret = !WSARecv(poll_read.sock, &buf, 1, NULL, &flags, &poll_read.ov, NULL)
            || WSAGetLastError() == WSA_IO_PENDING;
}

/* Starts the reads and then only waits for the next one */
static DWORD WINAPI poll_reader(void *arg)
{
    int i;

    for (i = 0; i < 3 * POLL_ROUNDS; i++)
    {
        WaitForSingleObject(poll_read.start, INFINITE);
        start_poll_read();
        SetEvent(poll_read.started);
    }
    WaitForSingleObject(poll_read.start, INFINITE);
    return 0;
}

/* A read that ends while the thread that waits for it runs in the JIT and learns
 * of it from the OVERLAPPED alone, as with WSAGetOverlappedResult or
 * HasOverlappedIoCompleted. For a pipe and a socket another process sends the data
 * once the page is trapped, as a thread of this one that returns from a system call
 * has FEX drop the old code. A file read ends in the call that starts it. */
static void read_poll(enum serialize how)
{
    static const char *const kinds[] = {"pipe", "socket", "file"};
    BYTE *warm = new_pages(PAGE, PAGE_EXECUTE_READWRITE), data[TRAPPED_READ_SIZE];
    struct sockaddr_in addr = {0};
    int round, kind, r, len = sizeof(addr), old[3] = {0};
    char name[64], path[MAX_PATH];
    HANDLE go_event, child, pipe, file, ofile, thread = NULL;
    SOCKET listener, server;
    ULONGLONG second;
    const int other = how != SERIALIZE_NONE;
    WSADATA wsa;
    DWORD done;

    second = __rdtsc();
    Sleep(100);
    second = (__rdtsc() - second) * 10;
    memset(data, 0x5a, sizeof(data));
    put_code(data, 2);
    if (!GetTempPathA(sizeof(path) - 32, path)) FAIL("GetTempPath: %lu", GetLastError());
    snprintf(path + strlen(path), 32, "fex-smoke-%lu.tmp", GetCurrentProcessId());
    file = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, CREATE_ALWAYS,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());
    if (!WriteFile(file, data, sizeof(data), &done, NULL)) FAIL("WriteFile: %lu", GetLastError());
    ofile = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (ofile == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-go-%lu", GetCurrentProcessId());
    if (!(go_event = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    memset(&poll_read, 0, sizeof(poll_read));
    poll_read.start = CreateEventA(NULL, FALSE, FALSE, NULL);
    poll_read.started = CreateEventA(NULL, FALSE, FALSE, NULL);
    snprintf(name, sizeof(name), "\\\\.\\pipe\\fex-smoke-poll-%lu", GetCurrentProcessId());
    pipe = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 1, 4096, 4096, 0, NULL);
    if (pipe == INVALID_HANDLE_VALUE) FAIL("CreateNamedPipe: %lu", GetLastError());
    if ((r = WSAStartup(MAKEWORD(2, 2), &wsa))) FAIL("WSAStartup: %d", r);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) || getsockname(listener, (struct sockaddr *)&addr, &len)
            || listen(listener, 1))
        FAIL("listening on the loopback address: %d", WSAGetLastError());
    child = start_child("sender_child", (void *)(ULONG_PTR)addr.sin_port);
    if ((server = accept(listener, NULL, NULL)) == INVALID_SOCKET) FAIL("accept: %d", WSAGetLastError());
    if (other && !(thread = CreateThread(NULL, 0, poll_reader, NULL, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());

    /* All ways through the loop, so that the rounds compile none of it */
    put_code(warm, 4);
    poll_read.ov.Internal = STATUS_PENDING;
    if (poll_and_call(&poll_read.ov, (void *)warm, second / 1000, how) != -1) FAIL("the wait ended");
    poll_read.ov.Internal = 0;
    if (poll_and_call(&poll_read.ov, (void *)warm, second, how) != 4) FAIL("the wait did not end");

    for (kind = 0; kind < 3; kind++)
        for (round = 0; round < POLL_ROUNDS; round++)
        {
            memset(&poll_read.ov, 0, sizeof(poll_read.ov));
            poll_read.ov.Internal = STATUS_PENDING;
            poll_read.file = kind == 1 ? NULL : kind ? ofile : pipe;
            poll_read.sock = server;
            poll_read.page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
            put_code(poll_read.page, 1);
            /* A file read writes at once, so the page is trapped before it */
            if (kind == 2) call_again(poll_read.page);
            if (!other) start_poll_read();
            else
            {
                SetEvent(poll_read.start);
                if (kind != 2 && WaitForSingleObject(poll_read.started, 10000)) FAIL("the reader hangs");
            }
            if (kind != 2)
            {
                if (!poll_read.ret || poll_read.ov.Internal != STATUS_PENDING) FAIL("the %s read did not wait", kinds[kind]);
                call_again(poll_read.page);
                SetEvent(go_event);
            }
            r = poll_and_call(&poll_read.ov, (void *)poll_read.page, 20 * second, how);
            if (r == -1) FAIL("the %s read did not end", kinds[kind]);
            if (other && kind == 2 && WaitForSingleObject(poll_read.started, 10000)) FAIL("the reader hangs");
            if (!poll_read.ret || poll_read.ov.Internal || poll_read.ov.InternalHigh != TRAPPED_READ_SIZE
                    || memcmp(poll_read.page, data, TRAPPED_READ_SIZE))
                FAIL("the %s read: %d, status %#lx, %lu bytes, %d in the code", kinds[kind], poll_read.ret,
                     (ULONG)poll_read.ov.Internal, (ULONG)poll_read.ov.InternalHigh, poll_read.page[1]);
            old[kind] += r != 2;
        }
    if (old[0] || old[1] || old[2])
        FAIL("the old code ran after %d pipe, %d socket and %d file reads of %d each, with %s before the call", old[0], old[1],
             old[2], POLL_ROUNDS, serialize_names[how]);
    end_child("sender_child", child);
    if (other)
    {
        SetEvent(poll_read.start);
        if (WaitForSingleObject(thread, 10000)) FAIL("the reader does not end");
        CloseHandle(thread);
    }
    closesocket(server);
    closesocket(listener);
    CloseHandle(pipe);
    CloseHandle(ofile);
    CloseHandle(file);
    CloseHandle(poll_read.start);
    CloseHandle(poll_read.started);
    CloseHandle(go_event);
}

/* The thread that polls started the read */
static void trapped_read_poll(void)
{
    read_poll(SERIALIZE_NONE);
}

/* Another thread did, and stays in a wait for something else. x86 promises the
 * new code then only once the thread that polls executes a serializing
 * instruction. FEX did not look for the write there, and ran the old code. */
static void trapped_read_poll_other(void)
{
    unsigned int regs[4];

    read_poll(SERIALIZE_CPUID);
    read_poll(SERIALIZE_IRET);
    guest_cpuid(0, regs);
    if (regs[0] < 7) return;
    guest_cpuid(7, regs);
    if (regs[3] & (1u << 14)) read_poll(SERIALIZE_SERIALIZE);
}

/* One read over more trapped pages, each apart from the next, than the list
 * that tells FEX about the writes has entries. The old code must go also then. */
static void trapped_read_many(void)
{
    const DWORD size = 2 * TRAPPED_MANY * PAGE;
    BYTE *pages = new_pages(size, PAGE_EXECUTE_READWRITE);
    char path[MAX_PATH];
    HANDLE file;
    DWORD done;
    int i, r;

    if (!GetTempPathA(sizeof(path) - 32, path)) FAIL("GetTempPath: %lu", GetLastError());
    snprintf(path + strlen(path), 32, "fex-smoke-%lu.tmp", GetCurrentProcessId());
    file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());
    for (i = 0; i < TRAPPED_MANY; i++) put_code(pages + 2 * i * PAGE, i + 1000);
    if (!WriteFile(file, pages, size, &done, NULL) || done != size) FAIL("WriteFile: %lu", GetLastError());
    for (i = 0; i < TRAPPED_MANY; i++)
    {
        put_code(pages + 2 * i * PAGE, i);
        if ((r = ((int (*)(void))(pages + 2 * i * PAGE))()) != i) FAIL("function %d returned %d", i, r);
    }
    SetFilePointer(file, 0, NULL, FILE_BEGIN);
    if (!ReadFile(file, pages, size, &done, NULL) || done != size)
        FAIL("ReadFile: %lu bytes, error %lu", done, GetLastError());
    for (i = 0; i < TRAPPED_MANY; i++)
        if ((r = ((int (*)(void))(pages + 2 * i * PAGE))()) != i + 1000)
            FAIL("function %d returned %d after the read", i, r);
    CloseHandle(file);
    if (!VirtualFree(pages, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
}

/* The flag FEX traps a page with means nothing in a call of the program: the
 * protect succeeds, as with any bit Wine doesn't know, and the page is as
 * read-only as without the flag. */
static void trap_flag_ignored(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE), *insn;
    void (*store)(BYTE *) = store_one(&insn);
    protect_fn protect_nt = ntdll_func("NtProtectVirtualMemory");
    MEMORY_BASIC_INFORMATION info;
    void *addr = page;
    SIZE_T size = PAGE;
    ULONG old = 0;
    char path[MAX_PATH];
    HANDLE file;
    DWORD done;
    LONG status;

    status = protect_nt(GetCurrentProcess(), &addr, &size, PAGE_READONLY | 0x01000000, &old);
    if (status || old != PAGE_READWRITE) FAIL("NtProtectVirtualMemory: status %#lx, old %#lx", status, old);
    if (!VirtualQuery(page, &info, sizeof(info)) || info.Protect != PAGE_READONLY)
        FAIL("protection %#lx", info.Protect);
    store(page);
    check_fault(AV, insn, 1, page);
    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileName: %lu", GetLastError());
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());
    if (ReadFile(file, page, 16, &done, NULL) || GetLastError() != ERROR_NOACCESS)
        FAIL("ReadFile into the read-only page: error %lu", GetLastError());
    if (page[0]) FAIL("the read wrote into the read-only page");
    CloseHandle(file);
}

static void decommit_compiled(void)
{
    BYTE *page = compiled_page();

    if (!VirtualFree(page, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
    call_gone_page(page);
}

/* VirtualAlloc over the committed page, not a VirtualProtect */
static void recommit_noaccess(void)
{
    BYTE *page = compiled_page();

    if (!VirtualAlloc(page, PAGE, MEM_COMMIT, PAGE_NOACCESS)) FAIL("VirtualAlloc: %lu", GetLastError());
    call_gone_page(page);
}

static void decommit_then_noaccess(void)
{
    BYTE *page = compiled_page();

    if (!VirtualFree(page, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
    if (!VirtualAlloc(page, PAGE, MEM_COMMIT, PAGE_NOACCESS)) FAIL("VirtualAlloc: %lu", GetLastError());
    call_gone_page(page);
}

/* An invalid opcode after a mov on an RWX page, which FEX rejects while it
 * decodes the block. */
static void invalid_opcode(void)
{
    static const BYTE code[] = {0xb9, 0x01, 0x00, 0x00, 0x00, 0x0f, 0x04, 0xc3};
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    void (*fn)(void) = (void *)page;

    memcpy(page, code, sizeof(code));
    set_code(page, PAGE);
    fn();
    check_fault(UD, page + 5, 0, NULL);
    if (fault_cx != 1) FAIL("cx %p, wanted 1", (void *)fault_cx);
}

/* What the handler of software_interrupts saw. interrupt_at is the INT. */
static BYTE *volatile interrupt_at;
static volatile LONG interrupt_faults;
static EXCEPTION_RECORD interrupt_record;
static CONTEXT interrupt_context;

/* In front of handler. Goes on behind the INT. */
static LONG CALLBACK interrupt_handler(EXCEPTION_POINTERS *e)
{
    if ((ULONG_PTR)CTX_PC(e->ContextRecord) - (ULONG_PTR)interrupt_at > 2) return EXCEPTION_CONTINUE_SEARCH;
    interrupt_faults++;
    interrupt_record = *e->ExceptionRecord;
    interrupt_context = *e->ContextRecord;
    CTX_PC(e->ContextRecord) = (ULONG_PTR)interrupt_at + 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* Interrupts that programs may not raise are an access violation at an unknown
 * address. In 32-bit code INT 4 is an overflow, reported behind the
 * instruction, and INT 2Eh an illegal instruction, where 64-bit code makes a
 * system call. windows/results/interrupts32.txt has the values of Windows.
 * Wine's 32-bit ntdll does get into FEX by an INT 2Eh, in a page of FEX's own,
 * and FEX ran any other one forever. The handler must see the registers at the
 * instruction, and the code must go on behind it. The second call of each round
 * starts at the INT: with FEX_DISKCACHE=1 its block is the one of FEX's page
 * when the program can't write to the code either, as the cache finds code
 * outside of images by its bytes and by whether it is writable. */
static void software_interrupts(void)
{
    static const struct
    {
        BYTE number;
        DWORD code;
        unsigned int address, pc; /* from the INT */
    } tests[] =
    {
#ifdef __i386__
        {0x04, EXCEPTION_INT_OVERFLOW, 1, 2},
        {0x2e, UD, 0, 0},
#endif
        {0x80, AV, 0, 0},
        {0xff, AV, 0, 0},
    };
    static const DWORD protections[] = {PAGE_EXECUTE_READWRITE, PAGE_EXECUTE_READ};
    /* mov eax, 0xfff; xor ecx, ecx; int number; add eax, 1; ret */
    static const BYTE code[] = {0xb8, 0xff, 0x0f, 0x00, 0x00, 0x31, 0xc9, 0xcd, 0x00, 0x05, 0x01, 0x00, 0x00, 0x00, 0xc3};
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    void *veh = AddVectoredExceptionHandler(1, interrupt_handler);
    EXCEPTION_RECORD *r = &interrupt_record;
    CONTEXT *c = &interrupt_context;
    unsigned int i, round, number, params;
    DWORD prot;
    int got;

    interrupt_at = page + 7;
    for (i = 0; i < ARRAYSIZE(tests) * ARRAYSIZE(protections); i++)
    {
        const unsigned int test = i / ARRAYSIZE(protections);

        prot = protections[i % ARRAYSIZE(protections)];
        number = tests[test].number;
        params = tests[test].code == AV ? 2 : 0;
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        memcpy(page, code, sizeof(code));
        page[8] = number;
        protect(page, PAGE, prot);
        FlushInstructionCache(GetCurrentProcess(), page, PAGE);
        interrupt_faults = 0;
        for (round = 0; round < 100; round++)
        {
            got = ((int (*)(void))(void *)page)();
            if (interrupt_faults != (LONG)(2 * round + 1) || r->ExceptionCode != tests[test].code
                    || r->ExceptionAddress != interrupt_at + tests[test].address || r->NumberParameters != params)
                FAIL("int %#x, protection %#lx, round %u: %ld exceptions, %#lx at %p with %lu parameters, wanted %#lx at %p with %u",
                     number, prot, round, interrupt_faults, r->ExceptionCode, r->ExceptionAddress, r->NumberParameters,
                     tests[test].code, interrupt_at + tests[test].address, params);
            if ((BYTE *)(ULONG_PTR)CTX_PC(c) != interrupt_at + tests[test].pc)
                FAIL("int %#x, protection %#lx: pc %p, wanted %p", number, prot, (void *)(ULONG_PTR)CTX_PC(c),
                     interrupt_at + tests[test].pc);
            if (params && (r->ExceptionInformation[0] || r->ExceptionInformation[1] != ~(ULONG_PTR)0))
                FAIL("int %#x: [0]=%p [1]=%p, wanted 0 and -1", number, (void *)r->ExceptionInformation[0],
                     (void *)r->ExceptionInformation[1]);
            /* ZF and PF of the xor, without CF, SF and OF */
            if (CTX_CX(c) || (c->EFlags & 0x8c5) != 0x44)
                FAIL("int %#x: cx %p, flags %#lx at the instruction", number, (void *)(ULONG_PTR)CTX_CX(c), c->EFlags);
            if (got != 0x1000) FAIL("int %#x: returned %#x, wanted 0x1000", number, got);
            ((void (*)(void))(void *)(page + 7))();
        }
    }
    RemoveVectoredExceptionHandler(veh);
}

/* A test ah, imm8 that ends the first of two pages, with its immediate on the
 * second. The fault is at the instruction, reported once, with the second page
 * in [1]. */
static BYTE *split_pages(DWORD prot)
{
    static const BYTE test_ah[] = {0xf6, 0xc4};
    BYTE *p = new_pages(2 * PAGE, prot);

    memset(p, 0x90, PAGE);
    memcpy(p + PAGE - sizeof(test_ah), test_ah, sizeof(test_ah));
    set_code(p, 2 * PAGE);
    return p;
}

static void split_run(BYTE *p)
{
    void (*fn)(void) = (void *)(p + PAGE - 2);

    fn();
    check_fault(AV, p + PAGE - 2, FETCH, p + PAGE);
}

static void split_noaccess(void)
{
    BYTE *p = split_pages(PAGE_EXECUTE_READWRITE);

    protect(p + PAGE, PAGE, PAGE_NOACCESS);
    split_run(p);
}

static void split_decommitted(void)
{
    BYTE *p = split_pages(PAGE_EXECUTE_READWRITE);

    if (!VirtualFree(p + PAGE, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
    split_run(p);
}

/* From a page that was never writable and executable at once */
static void split_private(void)
{
    BYTE *p = split_pages(PAGE_READWRITE);

    protect(p, PAGE, PAGE_EXECUTE_READ);
    protect(p + PAGE, PAGE, PAGE_NOACCESS);
    split_run(p);
}

/* 14 prefixes and an escape byte: the opcode is the 16th byte, past the limit of
 * 15, and there the fault is at the start of the instruction. */
static void put_overlong(BYTE *p)
{
    memset(p, 0x66, 14);
    p[14] = 0x0f;
    p[15] = 0x1f;
    p[16] = 0x00;
    p[17] = 0xc3;
}

static void overlong(void)
{
    BYTE *start = new_pages(PAGE, PAGE_EXECUTE_READWRITE) + 0x100;
    void (*fn)(void) = (void *)start;

    put_overlong(start);
    set_code(start, PAGE - 0x100);
    fn();
    check_fault(AV, start, FETCH, start);
}

/* The same on a page where a compile stopped at a guard. The fault is real and
 * the page is executable, which is what a fault on such a page that always ran
 * the instruction again would spin on. Each call must fault once. */
static void guard_then_overlong(DWORD prot)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    int i, r;

    put_code(page, 33);
    set_code(page, PAGE);
    protect(page, PAGE, prot | PAGE_GUARD);
    r = fn();
    check_guard("first call", page, 33, r);

    protect(page, PAGE, PAGE_READWRITE);
    put_overlong(page);
    protect(page, PAGE, prot);
    for (i = 1; i <= 20; i++)
    {
        fn();
        if (faults != i || fault_params != 2 || fault_info0 != FETCH
                || fault_info1 != (ULONG_PTR)page || fault_pc != (ULONG_PTR)page)
            FAIL("call %d: %ld faults, [0]=%p [1]=%p pc %p, wanted one more at %p", i, faults,
                 (void *)fault_info0, (void *)fault_info1, (void *)fault_pc, page);
    }
    if (guards != 1) FAIL("%ld guard exceptions", guards);
}

static void guard_then_overlong_rx(void)
{
    guard_then_overlong(PAGE_EXECUTE_READ);
}

static void guard_then_overlong_rwx(void)
{
    guard_then_overlong(PAGE_EXECUTE_READWRITE);
}

/* Window-proc callbacks that take turns with fetch faults FEX runs again. A
 * compile stops at each of a few free pages, and its block raises the fault.
 * Then a view of a section that is not an image goes onto each page, which
 * makes it executable without telling FEX, so the next call of each faults and
 * runs again. Under WOW64 a callback enters FEX's dispatcher again, deeper on
 * the 64-bit stack, and leaves it with a longjmp; a fault run again after it
 * must go on at the depth of the dispatcher that is left. Each callback's
 * 64-bit frame, which wow64 keeps in the WOW64_TLS_USERCALLBACKDATA slot of the
 * 64-bit TEB, is then where the first one was. On x86_64 the callback's own
 * stack stands in for it. */
#define DEPTH_ROUNDS 16
#define VIEW_SIZE 0x10000

static __typeof__(DefWindowProcA) *pDefWindowProcA;
static __typeof__(SendMessageTimeoutA) *pSendMessageTimeoutA;
static __typeof__(DestroyWindow) *pDestroyWindow;
static ULONGLONG depths[DEPTH_ROUNDS + 1];

static ULONGLONG callback_depth(volatile int *local)
{
#ifdef __i386__
    /* WowTebOffset of the 32-bit TEB, and TlsSlots[5] of the 64-bit one */
    BYTE *teb = (BYTE *)NtCurrentTeb();
    LONG offset = *(LONG *)(teb + 0xfdc);

    if (offset) return *(ULONGLONG *)(teb + offset + 0x1480 + 5 * 8);
#endif
    return (ULONG_PTR)local;
}

static LRESULT CALLBACK depth_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    volatile int local = 0;

    if (msg == WM_USER && wparam <= DEPTH_ROUNDS) depths[wparam] = callback_depth(&local);
    return pDefWindowProcA(hwnd, msg, wparam, lparam);
}

/* A message-only window of depth_proc, with depths cleared */
static HWND depth_window(void)
{
    static WNDCLASSA cls;
    HMODULE user32 = LoadLibraryA("user32.dll");
    __typeof__(RegisterClassA) *register_class;
    __typeof__(CreateWindowExA) *create_window;
    HWND hwnd;

    if (!user32) FAIL("LoadLibrary: %lu", GetLastError());
    create_window = (void *)GetProcAddress(user32, "CreateWindowExA");
    if (!cls.lpfnWndProc)
    {
        pDefWindowProcA = (void *)GetProcAddress(user32, "DefWindowProcA");
        pSendMessageTimeoutA = (void *)GetProcAddress(user32, "SendMessageTimeoutA");
        pDestroyWindow = (void *)GetProcAddress(user32, "DestroyWindow");
        register_class = (void *)GetProcAddress(user32, "RegisterClassA");
        cls.lpfnWndProc = depth_proc;
        cls.hInstance = GetModuleHandleA(NULL);
        cls.lpszClassName = "fex_callback_depth";
        if (!register_class(&cls)) FAIL("RegisterClass: %lu", GetLastError());
    }
    memset(depths, 0, sizeof(depths));
    hwnd = create_window(0, cls.lpszClassName, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, cls.hInstance, NULL);
    if (!hwnd) FAIL("CreateWindowEx: %lu", GetLastError());
    return hwnd;
}

static void callback_depth_send(HWND hwnd, int round)
{
    DWORD_PTR res;

    if (!pSendMessageTimeoutA(hwnd, WM_USER, round, 0, SMTO_NORMAL, 10000, &res))
        FAIL("SendMessageTimeout %d: %lu", round, GetLastError());
}

static void check_depths(void)
{
    int i;

    if (!depths[0]) FAIL("no callback");
    for (i = 1; i <= DEPTH_ROUNDS; i++)
        if (depths[i] != depths[0])
            FAIL("callback %d ran %lld bytes deeper than the first", i, (long long)(depths[0] - depths[i]));
}

static void callback_depth_retry(void)
{
    HWND hwnd = depth_window();
    HANDLE section;
    BYTE *base, *rw;
    int i, r;

    /* Everything that maps memory comes before the free, so that the range stays free */
    section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, VIEW_SIZE, NULL);
    rw = section ? MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, VIEW_SIZE) : NULL;
    if (!rw) FAIL("MapViewOfFile: %lu", GetLastError());
    put_code(rw, 24);
    base = VirtualAlloc(NULL, DEPTH_ROUNDS * VIEW_SIZE, MEM_RESERVE, PAGE_NOACCESS);
    if (!base || !VirtualFree(base, 0, MEM_RELEASE)) FAIL("VirtualAlloc: %lu", GetLastError());
    set_code(base, DEPTH_ROUNDS * VIEW_SIZE);
    for (i = 0; i < DEPTH_ROUNDS; i++)
    {
        void (*fn)(void) = (void *)(base + i * VIEW_SIZE);

        fn();
        if (faults != i + 1 || fault_pc != (ULONG_PTR)fn || fault_info0 != FETCH)
            FAIL("free page %d: %ld faults, [0]=%p pc %p, wanted one more at %p", i, faults,
                 (void *)fault_info0, (void *)fault_pc, fn);
    }
    for (i = 0; i < DEPTH_ROUNDS; i++)
        if (MapViewOfFileEx(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, VIEW_SIZE, base + i * VIEW_SIZE)
                != base + i * VIEW_SIZE)
            FAIL("MapViewOfFileEx %d: %lu", i, GetLastError());

    for (i = 0; i < DEPTH_ROUNDS; i++)
    {
        int (*fn)(void) = (void *)(base + i * VIEW_SIZE);

        callback_depth_send(hwnd, i);
        r = fn();
        if (r != 24) FAIL("view %d returned %d", i, r);
    }
    callback_depth_send(hwnd, DEPTH_ROUNDS);
    if (faults != DEPTH_ROUNDS) FAIL("%ld faults in the views", faults - DEPTH_ROUNDS);
    check_depths();

    pDestroyWindow(hwnd);
    for (i = 0; i < DEPTH_ROUNDS; i++) UnmapViewOfFile(base + i * VIEW_SIZE);
    UnmapViewOfFile(rw);
    CloseHandle(section);
}

/* A 15 byte nop, so that a block spans pages. Each page ends with a one byte
 * nop, so no instruction crosses a page, or with the ret. */
static void fill_page(BYTE *p, int last)
{
    static const BYTE nop15[15] = {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x0f, 0x1f, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00};
    int i;

    for (i = 0; i + 15 <= PAGE; i += 15) memcpy(p + i, nop15, 15);
    p[PAGE - 1] = last ? 0xc3 : 0x90;
}

/* New bytes in the second nop of a filled page, so that FEX compiles the page
 * instead of taking back the block it kept for the bytes before (kept_code).
 * The page must be writable. */
#define RENEW_OFFSET (15 + 11)
static void renew_page(BYTE *p)
{
    static int count;

    count++;
    memcpy(p + RENEW_OFFSET, &count, sizeof(count));
}

static volatile LONG stop, sled_calls;

static DWORD WINAPI sled_caller(void *arg)
{
    void (*fn)(void) = arg;

    while (!stop)
    {
        fn();
        InterlockedIncrement(&sled_calls);
    }
    return 0;
}

/* Takes the last page of a sled away and gives it back while another thread
 * runs and compiles it, which takes new bytes each time. The page stays away for
 * a while, so that compiles also find it missing.
 *
 * A fault in the cycles does not show that FEX dropped code: each protect back
 * to RX invalidates the sled, and a decommit can overtake the compile after it.
 * So the page goes once more with the sled compiled. Its bytes stay as they
 * are, so only a fetch fault shows the code went: the other thread may finish
 * the calls it is in, and then has to fetch from the page. Under FEX_SMCCHECKS=full,
 * compiled code reads the guest's bytes before each instruction, and a fault in
 * that read must reach the guest as the instruction's fetch fault, so a read
 * fault fails the case. A call in flight on the page then faults at its next
 * instruction, anywhere in the page, as on Windows, so any fetch fault on the
 * page passes; the first one's offset is printed. This counts calls, so it does
 * not depend on how fast the machine is. */
static void decommit_race(void)
{
    BYTE *sled = new_pages(SLED_SIZE, PAGE_READWRITE);
    BYTE *page = sled + (SLED_PAGES - 1) * PAGE;
    HANDLE thread;
    LONG calls, ran, before;
    ULONG_PTR first;
    int i;

    for (i = 0; i < SLED_PAGES; i++) fill_page(sled + i * PAGE, i == SLED_PAGES - 1);
    protect(sled, SLED_SIZE, PAGE_EXECUTE_READ);
    set_code(sled, SLED_SIZE);
    thread = CreateThread(NULL, 0, sled_caller, sled, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    while (!sled_calls) YieldProcessor();
    for (i = 0; i < DECOMMIT_CYCLES; i++)
    {
        if (!VirtualFree(page, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
        spin(rand() % 2 ? (unsigned int)rand() * 64u : 0);
        if (!VirtualAlloc(page, PAGE, MEM_COMMIT, PAGE_READWRITE)) FAIL("VirtualAlloc: %lu", GetLastError());
        fill_page(page, 1);
        renew_page(page);
        protect(page, PAGE, PAGE_EXECUTE_READ);
        spin(rand() % 20000);
    }

    /* Two calls, so that one ran whole after the last protect */
    calls = sled_calls;
    while (sled_calls - calls < 2) YieldProcessor();
    before = fetch_faults;
    if (!VirtualFree(page, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
    calls = sled_calls;
    for (;;)
    {
        /* In this order: the handler counts a fetch fault before its call ends,
         * so calls counted here that show no fetch fault below had none. */
        ran = sled_calls;
        if (fetch_faults != before) break;
        if (ran - calls > STALE_CALLS)
            FAIL("%d calls after the decommit and no fetch fault, [1]=%p", STALE_CALLS, (void *)fault_info1);
        YieldProcessor();
    }
    first = fault_info1;
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
    /* The first fault and, with the thread stopped, the last one */
    if (first - (ULONG_PTR)page >= PAGE || fault_info1 - (ULONG_PTR)page >= PAGE)
        FAIL("[1]=%p, last %p, wanted addresses on %p", (void *)first, (void *)fault_info1, page);
    if (read_faults) FAIL("%ld read faults in the sled", read_faults);
    printf("wine-build smoke test: %s decommit_race fetch fault at page offset %#lx\n", ARCH,
           (unsigned long)(first - (ULONG_PTR)page));
}

static volatile LONG go, done;
static volatile LONG guard_ready, guard_wrong;

static DWORD WINAPI guard_race_thread(void *arg)
{
    int (*fn)(void) = arg;
    LONG seen = 0;

    InterlockedIncrement(&guard_ready);
    while (!stop)
    {
        LONG round = go;

        if (round == seen)
        {
            YieldProcessor();
            continue;
        }
        seen = round;
        if ((BYTE)fn() != 22) InterlockedIncrement(&guard_wrong);
        InterlockedIncrement(&done);
    }
    return 0;
}

/* Threads run into one guard page at once. Windows raises one exception and the
 * code runs in the others, so no thread may fault. Every other round has new
 * bytes above the low one of the value, so that the threads compile the code, and
 * in the others FEX can take back the block it kept. With the main thread they all
 * spin, so there are no more of them than a runner of 3 CPUs has room for. */
static void guard_race(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    HANDLE threads[GUARD_THREADS];
    LONG wanted = 0;
    int i;

    put_code(page, 22);
    set_code(page, PAGE);
    for (i = 0; i < GUARD_THREADS; i++)
    {
        threads[i] = CreateThread(NULL, 0, guard_race_thread, page, 0, NULL);
        if (!threads[i]) FAIL("CreateThread: %lu", GetLastError());
    }
    while (guard_ready != GUARD_THREADS) YieldProcessor();
    for (i = 1; i <= GUARD_ROUNDS; i++)
    {
        if (i % 2)
        {
            protect(page, PAGE, PAGE_READWRITE);
            put_code(page, 22 + (i << 8));
        }
        protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
        wanted += GUARD_THREADS;
        go = i;
        while (done != wanted) YieldProcessor();
    }
    stop = 1;
    WaitForMultipleObjects(GUARD_THREADS, threads, TRUE, INFINITE);
    if (guards != GUARD_ROUNDS) FAIL("%ld guard exceptions, wanted %d", guards, GUARD_ROUNDS);
    if (faults) FAIL("%ld faults in threads that lost the race, [0]=%p [1]=%p", faults,
                     (void *)fault_info0, (void *)fault_info1);
    if (guard_wrong) FAIL("%ld calls returned the wrong value", guard_wrong);
}

static DWORD WINAPI guard_caller(void *arg)
{
    int (*fn)(void) = arg;

    while (!stop)
        if ((BYTE)fn() != 23) InterlockedIncrement(&guard_wrong);
    return 0;
}

/* Arms the guard of a page while another thread keeps calling its code, so a
 * call can be in code compiled before the arm, or compile it. Every other arm
 * comes after new bytes above the low one of the value, as FEX takes back the
 * block it kept for the old ones. Each arm raises one guard exception, at the
 * fetch of an instruction on the page, and nothing faults.
 * Under FEX_SMCCHECKS=full that code reads the page before it runs it, and the
 * read stands in for the fetch. */
static void guard_while_running(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    HANDLE thread;
    int i;

    put_code(page, 23);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    set_code(page, PAGE);
    thread = CreateThread(NULL, 0, guard_caller, page, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    for (i = 1; i <= GUARD_ROUNDS; i++)
    {
        if (i % 2)
        {
            int value = 23 + (i << 8);

            protect(page, PAGE, PAGE_EXECUTE_READWRITE);
            memcpy(page + 1, &value, 4);
        }
        protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
        while (guards != i && !faults) YieldProcessor();
        if (faults) break;
    }
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
    if (faults) FAIL("%ld faults, [0]=%p [1]=%p", faults, (void *)fault_info0, (void *)fault_info1);
    /* At either instruction: under FEX_SMCCHECKS=full an arm can land between
     * the reads of the mov and the ret */
    if (read_guards || guard_info1 != guard_pc
            || (guard_pc != (ULONG_PTR)page && guard_pc != (ULONG_PTR)page + 5))
        FAIL("%ld of %ld guard exceptions not a fetch, last [0]=%p [1]=%p pc %p", read_guards, guards,
             (void *)guard_info0, (void *)guard_info1, (void *)guard_pc);
    if (guard_wrong) FAIL("%ld calls returned the wrong value", guard_wrong);
}

static DWORD WINAPI rwx_caller(void *arg)
{
    void (*fn)(void) = arg;
    LONG seen = 0;

    while (!stop)
    {
        if (go == seen)
        {
            YieldProcessor();
            continue;
        }
        seen = go;
        fn();
        done = seen;
    }
    return 0;
}

static double seconds_since(LARGE_INTEGER start)
{
    LARGE_INTEGER now, freq;

    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return (double)(now.QuadPart - start.QuadPart) / freq.QuadPart;
}

/* How many rounds of spin() one and a half compiles of the code that starts on
 * the page, a filled one, take, for a race to place something in a compile
 * another thread runs. Leaves the page RW. */
static unsigned int compile_spins(BYTE *page)
{
    void (*fn)(void) = (void *)page;
    double compile_time = 1e9, elapsed;
    LARGE_INTEGER start;
    int i;

    for (i = 0; i < 50; i++)
    {
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        renew_page(page);
        QueryPerformanceCounter(&start);
        fn();
        elapsed = seconds_since(start);
        if (elapsed < compile_time) compile_time = elapsed;
        protect(page, PAGE, PAGE_READWRITE);
    }
    QueryPerformanceCounter(&start);
    spin(1000000);
    return (unsigned int)(compile_time * 1.5 / (seconds_since(start) / 1000000)) + 1;
}

static void spin_below(unsigned int range)
{
    spin(((unsigned int)rand() * 32768u + (unsigned int)rand()) % range);
}

/* RWX to RW racing a compile, then a write from the guest, which must not
 * fault: a compile that protects the page after the guest's protect leaves it
 * read-only. That takes the few microseconds after the guest's protect, so the
 * protect is placed by what a compile takes. */
static void rwx_to_rw_race(void)
{
    const char *smc = getenv("FEX_SMCCHECKS");
    int rounds = smc && !strcmp(smc, "full") ? RWX_ROUNDS_FULL : RWX_ROUNDS;
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    unsigned int range;
    HANDLE thread;
    int i;

    fill_page(page, 1);
    set_code(page, PAGE);
    range = compile_spins(page);

    thread = CreateThread(NULL, 0, rwx_caller, page, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    for (i = 1; i <= rounds; i++)
    {
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        renew_page(page);
        go = i;
        spin_below(range);
        protect(page, PAGE, PAGE_READWRITE);
        ((volatile BYTE *)page)[0] = 0x66;
        while (done != i) YieldProcessor();
    }
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
}

enum {STORE_PLAIN, STORE_ADD, STORE_EXCHANGE, STORE_COMPARE, STORE_KINDS};

struct page_stores
{
    volatile LONG *page;
    int kind;
};

static DWORD WINAPI page_storer(void *arg)
{
    const struct page_stores *stores = arg;
    LONG i;

    for (i = 0; !stop; i++)
    {
        volatile LONG *p = stores->page + (i & 255);

        switch (stores->kind)
        {
        case STORE_PLAIN: *p = i; break;
        case STORE_ADD: InterlockedExchangeAdd(p, 1); break;
        case STORE_EXCHANGE: InterlockedExchange(p, i); break;
        /* half of them don't store, but need a writable page too */
        case STORE_COMPARE: InterlockedCompareExchange(p, i & 0xffff, (i & 256) ? *p : -1); break;
        }
    }
    return 0;
}

/* Stores and locked operations on a page that is always writable while another
 * thread takes it from RWX, where its code runs once, to RW and back. One that
 * hits FEX's trap just before the page becomes RW must not fault. */
static void rwx_to_rw_store(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    struct page_stores stores = {(volatile LONG *)(page + 0x800), 0};
    HANDLE thread;
    int i;

    page[0] = 0xc3;
    for (; stores.kind < STORE_KINDS; stores.kind++)
    {
        stop = 0;
        thread = CreateThread(NULL, 0, page_storer, &stores, 0, NULL);
        if (!thread) FAIL("CreateThread: %lu", GetLastError());
        for (i = 0; i < RWX_STORE_ROUNDS; i++)
        {
            protect(page, PAGE, PAGE_EXECUTE_READWRITE);
            ((void (*)(void))page)();
            protect(page, PAGE, PAGE_READWRITE);
        }
        stop = 1;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
}

/* A write to a page made read-only after RWX is the guest's access violation,
 * raised once, though the page left FEX's list of writable code just before */
static void rwx_to_readonly_write(void)
{
    BYTE *page = trapped_page(), *insn;
    void (*store)(BYTE *) = store_one(&insn);
    int i;

    for (i = 0; i < 3; i++)
    {
        call_again(page);
        protect(page, PAGE, PAGE_READONLY);
        faults = 0;
        store(page + 0x10);
        check_fault(AV, insn, 1, page + 0x10);
        if (page[0x10]) FAIL("round %d: the write went through", i);
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
    }
}

static DWORD WINAPI split_adder(void *arg)
{
    int i;

    for (i = 0; i < SPLIT_ADDS; i++) __asm__ volatile("lock addl $1, %0" : "+m"(*(int *)arg) : : "cc");
    return 0;
}

static void split_adds(BYTE *pages, DWORD offset)
{
    HANDLE threads[SPLIT_THREADS];
    int i, sum;

    memset(pages + offset, 0, sizeof(sum));
    for (i = 0; i < SPLIT_THREADS; i++)
        if (!(threads[i] = CreateThread(NULL, 0, split_adder, pages + offset, 0, NULL)))
            FAIL("CreateThread: %lu", GetLastError());
    if (WaitForMultipleObjects(SPLIT_THREADS, threads, TRUE, 10000)) FAIL("offset %lu: the threads hang", offset);
    for (i = 0; i < SPLIT_THREADS; i++) CloseHandle(threads[i]);
    memcpy(&sum, pages + offset, sizeof(sum));
    if (sum != SPLIT_THREADS * SPLIT_ADDS)
        FAIL("offset %lu: %d of %d locked adds lost", offset, SPLIT_THREADS * SPLIT_ADDS - sum, SPLIT_THREADS * SPLIT_ADDS);
}

/* Locked adds of several threads on an operand over a 16-byte, a cache line and
 * a page boundary, where Arm has no atomic. On x86 none is lost. */
static void split_lock(void)
{
    static const DWORD offsets[] = {14, 62, PAGE - 2};
    BYTE *pages = new_pages(2 * PAGE, PAGE_READWRITE);
    unsigned int i;

    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) split_adds(pages, offsets[i]);
}

struct split_operand
{
    BYTE *p;
    int size;
};

#define SPLIT_LIMIT 10000 /* ms for the operations on one operand, which take well below a second */

static volatile LONG split_storing;

/* Stops by itself after SPLIT_LIMIT, so that operations its stores hold up can go on and the test can report them */
static DWORD WINAPI split_storer(void *arg)
{
    const struct split_operand *op = arg;
    volatile BYTE *below = op->p - 1, *above = op->p + op->size;
    const ULONGLONG start = GetTickCount64();
    unsigned int i;

    split_storing = 1;
    for (i = 1; split_storing; i++)
    {
        ++*below;
        ++*above;
        if (!(i % 0x100000) && GetTickCount64() - start >= SPLIT_LIMIT) break;
    }
    return 0;
}

/* Locked operations of one thread on an operand over a 16-byte, a cache line and
 * a page boundary, while another one stores to the bytes on both sides of it. Arm
 * needs two exchanges for the operand, which cover such bytes too. Every operation
 * has to take place once and to report that, and the stores must not hold it up. */
static void split_lock_neighbour(void)
{
    static const struct {DWORD offset; int size;} operands[] = {{14, 4}, {62, 4}, {10, 8}, {58, 8},
                                                                {PAGE - 2, 4}, {PAGE - 6, 8}};
    BYTE *pages = new_pages(2 * PAGE, PAGE_READWRITE);
    unsigned int i, j;

    for (i = 0; i < sizeof(operands) / sizeof(operands[0]); i++)
    {
        struct split_operand op = {pages + operands[i].offset, operands[i].size};
        const ULONGLONG step = op.size == 4 ? 0x10001 : 0x1000000010001ull;
        ULONGLONG want = 0, got = 0, time;
        unsigned int failed = 0;
        HANDLE thread;

        memset(op.p, 0, op.size);
        split_storing = 0;
        time = GetTickCount64();
        if (!(thread = CreateThread(NULL, 0, split_storer, &op, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
        while (!split_storing) Sleep(1);
        if (op.size == 4)
        {
            for (j = 0; j < SPLIT_ADDS; j++, want += step)
                __asm__ volatile("lock addl %1, %0" : "+m"(*(DWORD *)op.p) : "r"((DWORD)step) : "cc");
            memcpy(&got, op.p, op.size);
            if ((DWORD)got != (DWORD)want)
                FAIL("offset %lu: %#lx after the adds, wanted %#lx", operands[i].offset, (DWORD)got, (DWORD)want);
        }
        for (j = 0; j < SPLIT_ADDS && !failed; j++, want += step)
        {
            const ULONGLONG next = want + step;
            BYTE stored;

            if (op.size == 4)
            {
                DWORD old = want;

                __asm__ volatile("lock cmpxchgl %3, %0\n\tsete %2" : "+m"(*(DWORD *)op.p), "+a"(old), "=q"(stored)
                                 : "r"((DWORD)next) : "cc");
            }
            else
            {
                DWORD low = want, high = want >> 32;

                __asm__ volatile("lock cmpxchg8b %0\n\tsete %%cl" : "+m"(*(ULONGLONG *)op.p), "+a"(low), "+d"(high),
                                 "=c"(stored) : "b"((DWORD)next), "3"((DWORD)(next >> 32)) : "cc");
            }
            if (!stored) failed = j + 1;
        }
        time = GetTickCount64() - time;
        memcpy(&got, op.p, op.size);
        split_storing = 0;
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        if (time >= SPLIT_LIMIT)
            FAIL("offset %lu: the operations on %d bytes took %llu ms next to the stores", operands[i].offset, op.size,
                 time);
        if (failed)
            FAIL("offset %lu: compare exchange %u of %d bytes failed, the value is %#llx", operands[i].offset, failed,
                 op.size, got);
        if (op.size == 4) want = (DWORD)want;
        if (got != want) FAIL("offset %lu: %#llx, wanted %#llx", operands[i].offset, got, want);
    }
}

/* The locked instructions of split_lock_fault. Each function runs one with its operand at DI, name##_at is the
 * address of the instruction. */
#ifdef __x86_64__
#define SPLIT_DI "(%rdi)"
#else
#define SPLIT_DI "(%edi)"
#endif
#define SPLIT_CODE(name, insn)                                                                   \
    asm(".text\n" #name ":\n\tnop\n" #name "_at:\n\t" insn "\n\tret\n");                          \
    extern const BYTE name[] asm(#name), name##_at[] asm(#name "_at")

SPLIT_CODE(split_add16, "lock addw $0x101, " SPLIT_DI);
SPLIT_CODE(split_add, "lock addl $0x10001, " SPLIT_DI);
SPLIT_CODE(split_xor, "lock xorl %ecx, " SPLIT_DI);
SPLIT_CODE(split_and, "lock andl %ecx, " SPLIT_DI);
SPLIT_CODE(split_xadd, "lock xaddl %ecx, " SPLIT_DI);
SPLIT_CODE(split_xchg, "xchgl %ecx, " SPLIT_DI);
SPLIT_CODE(split_cmpxchg, "lock cmpxchgl %ecx, " SPLIT_DI);
SPLIT_CODE(split_cmpxchg8b, "lock cmpxchg8b " SPLIT_DI);
#ifdef __x86_64__
SPLIT_CODE(split_xadd64, "lock xaddq %rcx, " SPLIT_DI);
SPLIT_CODE(split_cmpxchg64, "lock cmpxchgq %rcx, " SPLIT_DI);
#endif

typedef struct
{
    ULONG_PTR ax, bx, cx, dx;
} split_regs;

#define SPLIT_BYTES 32 /* of memory around the operand that split_lock_fault compares */

static const BYTE *volatile split_fn, *volatile split_at; /* the function and its locked instruction */
static BYTE *volatile fault_pages; /* two pages, of which one or both fault */
static split_regs split_seen; /* what the last context of split_handler had */
static volatile ULONG_PTR split_di;
static volatile DWORD split_codes[4];
static volatile ULONG_PTR split_addresses[4];
static volatile LONG split_faults;
static volatile BOOL split_exit; /* whether split_handler ends the thread */

/* In front of handler. Makes the page writable, or ends the thread. */
static LONG CALLBACK split_handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    CONTEXT *c = e->ContextRecord;
    ULONG_PTR address = r->ExceptionInformation[1];
    LONG n;

    if (!fault_pages || (r->ExceptionCode != AV && r->ExceptionCode != EXCEPTION_GUARD_PAGE))
        return EXCEPTION_CONTINUE_SEARCH;
    if (r->ExceptionAddress != split_at || (const BYTE *)(ULONG_PTR)CTX_PC(c) != split_at)
        FAIL("exception %#lx at %p, pc %p, wanted %p, [0]=%p [1]=%p", r->ExceptionCode, r->ExceptionAddress,
             (void *)(ULONG_PTR)CTX_PC(c), split_at, (void *)r->ExceptionInformation[0], (void *)address);
    if (r->NumberParameters != 2 || r->ExceptionInformation[0] != 1 || address - (ULONG_PTR)fault_pages >= 2 * PAGE)
        FAIL("exception %#lx with %lu parameters, [0]=%p [1]=%p, wanted 2 and a write to %p", r->ExceptionCode,
             r->NumberParameters, (void *)r->ExceptionInformation[0], (void *)address, fault_pages);
    n = InterlockedIncrement(&split_faults);
    if (n > 4) FAIL("still faults, at %p", (void *)address);
    split_codes[n - 1] = r->ExceptionCode;
    split_addresses[n - 1] = address;
#ifdef __x86_64__
    split_seen = (split_regs){c->Rax, c->Rbx, c->Rcx, c->Rdx};
    split_di = c->Rdi;
#else
    split_seen = (split_regs){c->Eax, c->Ebx, c->Ecx, c->Edx};
    split_di = c->Edi;
#endif
    if (split_exit) ExitThread(7);
    if (r->ExceptionCode == AV) protect((void *)(address & ~(ULONG_PTR)(PAGE - 1)), PAGE, PAGE_READWRITE);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void split_call(BYTE *operand, split_regs *regs)
{
    asm volatile("call *%[fn]" : "+a"(regs->ax), "+b"(regs->bx), "+c"(regs->cx), "+d"(regs->dx)
                 : [fn] "m"(split_fn), "D"(operand) : "memory", "cc");
}

static DWORD WINAPI split_call_thread(void *operand)
{
    split_regs regs = {0};

    split_call(operand, &regs);
    return 0;
}

/* Locked operations on an operand over a 16-byte boundary that faults, in the
 * page of its first byte, in the next one or in both. FEX runs such an operation
 * in several accesses of its own. The handler has to see one write of the
 * locked instruction with the program's registers, and when it makes the page
 * writable, the operation has to take place once. */
static void split_lock_fault(void)
{
    static const struct
    {
        const char *name;
        const BYTE *code, *at;
        int size;
        BOOL differs; /* EAX is not the value in memory */
    } ops[] =
    {
        {"add of 2 bytes", split_add16, split_add16_at, 2},
        {"add", split_add, split_add_at, 4},
        {"xor", split_xor, split_xor_at, 4},
        {"and", split_and, split_and_at, 4},
        {"xadd", split_xadd, split_xadd_at, 4},
        {"xchg", split_xchg, split_xchg_at, 4},
        {"cmpxchg", split_cmpxchg, split_cmpxchg_at, 4},
        {"cmpxchg of another value", split_cmpxchg, split_cmpxchg_at, 4, TRUE},
        {"cmpxchg8b", split_cmpxchg8b, split_cmpxchg8b_at, 8},
        {"cmpxchg8b of another value", split_cmpxchg8b, split_cmpxchg8b_at, 8, TRUE},
#ifdef __x86_64__
        {"xadd of 8 bytes", split_xadd64, split_xadd64_at, 8},
        {"cmpxchg of 8 bytes", split_cmpxchg64, split_cmpxchg64_at, 8},
#endif
    };
    static const struct
    {
        const char *name;
        DWORD low, high; /* the protections of the two pages */
        int first, second; /* the pages of the expected faults, -1 for none */
        BOOL inside; /* the operand is over a 16-byte boundary of the second page */
    } places[] =
    {
        {"no access to the second page", PAGE_READWRITE, PAGE_NOACCESS, 1, -1},
        {"no access to the first page", PAGE_NOACCESS, PAGE_READWRITE, 0, -1},
        {"no access to both pages", PAGE_NOACCESS, PAGE_NOACCESS, 0, 1},
        {"a read-only second page", PAGE_READWRITE, PAGE_READONLY, 1, -1},
        {"a read-only first page", PAGE_READONLY, PAGE_READWRITE, 0, -1},
        {"two read-only pages", PAGE_READONLY, PAGE_READONLY, 0, 1},
        {"a second guard page", PAGE_READWRITE, PAGE_READWRITE | PAGE_GUARD, 1, -1},
        {"a first guard page", PAGE_READWRITE | PAGE_GUARD, PAGE_READWRITE, 0, -1},
        {"no access to its only page", PAGE_READWRITE, PAGE_NOACCESS, 1, -1, TRUE},
    };
    static const ULONGLONG value = 0x8899aabbccddeeffull;
    BYTE *pages = new_pages(2 * PAGE, PAGE_READWRITE), *aligned = new_pages(PAGE, PAGE_READWRITE);
    void *veh = AddVectoredExceptionHandler(1, split_handler);
    unsigned int i, j;

    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
    {
        const int size = ops[i].size;
        split_regs start = {(ULONG_PTR)value, 0x10203040, (ULONG_PTR)0x5060708090a0b0c0ull, (DWORD)(value >> 32)}, want;

        if (size == 8 && ops[i].code == split_cmpxchg8b) start.ax = (DWORD)value;
        if (ops[i].differs) start.ax ^= 0x100;
        split_fn = ops[i].code;
        split_at = ops[i].at;
        fault_pages = NULL;
        want = start;
        memcpy(aligned, &value, size);
        split_call(aligned, &want);

        for (j = 0; j < sizeof(places) / sizeof(places[0]); j++)
        {
            BYTE *operand = pages + PAGE + (places[j].inside ? 16 : 0) - size / 2, *around = operand - SPLIT_BYTES / 2;
            const int want_faults = places[j].second < 0 ? 1 : 2;
            const DWORD want_code = (places[j].low | places[j].high) & PAGE_GUARD ? EXCEPTION_GUARD_PAGE : AV;
            BYTE memory[SPLIT_BYTES];
            split_regs regs = start;
            int k;

            memset(around, 0x55, SPLIT_BYTES);
            memcpy(operand, &value, size);
            memcpy(memory, around, SPLIT_BYTES);
            memcpy(memory + SPLIT_BYTES / 2, aligned, size);
            split_faults = 0;
            fault_pages = pages;
            protect(pages, PAGE, places[j].low);
            protect(pages + PAGE, PAGE, places[j].high);
            split_call(operand, &regs);
            fault_pages = NULL;

            if (split_faults != want_faults)
                FAIL("%s, %s: %ld faults, wanted %d", ops[i].name, places[j].name, split_faults, want_faults);
            for (k = 0; k < want_faults; k++)
            {
                const int page = k ? places[j].second : places[j].first;
                BYTE *address = page && !places[j].inside ? pages + PAGE : operand;

                if (split_codes[k] != want_code || split_addresses[k] != (ULONG_PTR)address)
                    FAIL("%s, %s: fault %d is %#lx at %p, wanted %#lx at %p", ops[i].name, places[j].name, k,
                         split_codes[k], (void *)split_addresses[k], want_code, address);
            }
            if (memcmp(&split_seen, &start, sizeof(start)) || split_di != (ULONG_PTR)operand)
                FAIL("%s, %s: the handler saw %p %p %p %p, wanted %p %p %p %p", ops[i].name, places[j].name,
                     (void *)split_seen.ax, (void *)split_seen.bx, (void *)split_seen.cx, (void *)split_seen.dx,
                     (void *)start.ax, (void *)start.bx, (void *)start.cx, (void *)start.dx);
            if (memcmp(&regs, &want, sizeof(want)))
                FAIL("%s, %s: registers %p %p %p %p, wanted %p %p %p %p", ops[i].name, places[j].name,
                     (void *)regs.ax, (void *)regs.bx, (void *)regs.cx, (void *)regs.dx, (void *)want.ax,
                     (void *)want.bx, (void *)want.cx, (void *)want.dx);
            protect(pages, 2 * PAGE, PAGE_READWRITE);
            if (memcmp(around, memory, SPLIT_BYTES)) FAIL("%s, %s: wrong memory", ops[i].name, places[j].name);
        }
    }
    RemoveVectoredExceptionHandler(veh);
}

/* A handler that ends the thread on such a fault. Other threads must still be
 * able to allocate memory and to run split locked operations. */
static void split_lock_fault_exit(void)
{
    BYTE *pages = new_pages(2 * PAGE, PAGE_READWRITE);
    void *veh = AddVectoredExceptionHandler(1, split_handler);
    DWORD exit_code;
    HANDLE thread;
    int i;

    split_fn = split_add;
    split_at = split_add_at;
    for (i = 0; i < 10; i++)
    {
        split_faults = 0;
        split_exit = TRUE;
        fault_pages = pages;
        protect(pages + PAGE, PAGE, PAGE_NOACCESS);
        if (!(thread = CreateThread(NULL, 0, split_call_thread, pages + PAGE - 2, 0, NULL)))
            FAIL("CreateThread: %lu", GetLastError());
        if (WaitForSingleObject(thread, 10000)) FAIL("round %d: the thread does not end", i);
        if (!GetExitCodeThread(thread, &exit_code) || exit_code != 7 || split_faults != 1)
            FAIL("round %d: exit code %lu after %ld faults, wanted 7 after 1", i, exit_code, split_faults);
        CloseHandle(thread);
        split_exit = FALSE;
        fault_pages = NULL;
        VirtualFree(new_pages(PAGE, PAGE_READWRITE), 0, MEM_RELEASE);
        protect(pages, 2 * PAGE, PAGE_READWRITE);
    }
    split_adds(pages, PAGE - 2);
    RemoveVectoredExceptionHandler(veh);
}

static volatile LONG stack_overflows;
static BYTE *volatile stack_operand;

static LONG CALLBACK stack_handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    const BYTE *pc = (const BYTE *)(ULONG_PTR)CTX_PC(e->ContextRecord);

    if (!stack_operand) return EXCEPTION_CONTINUE_SEARCH;
    if (r->ExceptionCode != EXCEPTION_STACK_OVERFLOW || r->ExceptionAddress != split_add_at || pc != split_add_at)
        FAIL("exception %#lx at %p, pc %p, wanted %#lx at %p", r->ExceptionCode, r->ExceptionAddress, pc,
             EXCEPTION_STACK_OVERFLOW, split_add_at);
    if (r->NumberParameters != 2 || r->ExceptionInformation[0] != 1 ||
        r->ExceptionInformation[1] != (ULONG_PTR)stack_operand)
        FAIL("%lu parameters, [0]=%p [1]=%p, wanted 2 and a write to %p", r->NumberParameters,
             (void *)r->ExceptionInformation[0], (void *)r->ExceptionInformation[1], stack_operand);
    InterlockedIncrement(&stack_overflows);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI split_stack_thread(void *arg)
{
    BYTE *page = ((NT_TIB *)NtCurrentTeb())->StackLimit;
    MEMORY_BASIC_INFORMATION info;
    split_regs regs = {0};

    if (!VirtualQuery(page, &info, sizeof(info))) FAIL("VirtualQuery: %lu", GetLastError());
    while (!stack_overflows)
    {
        page -= PAGE;
        if (page <= (BYTE *)info.AllocationBase) FAIL("no stack overflow down to %p", page);
        stack_operand = page + PAGE / 2 - 2;
        split_call(stack_operand, &regs);
        if (*(int *)stack_operand != 0x10001) FAIL("%#x at %p, wanted 0x10001", *(int *)stack_operand, stack_operand);
    }
    stack_operand = NULL;
    return 0;
}

/* Split locked operations on one guard page of the stack after the other. The
 * stack grows without an exception until its last one, which raises a stack
 * overflow at the locked instruction and is accessible from then on. */
static void split_lock_stack(void)
{
    BYTE *pages = new_pages(2 * PAGE, PAGE_READWRITE);
    void *veh = AddVectoredExceptionHandler(1, stack_handler);
    HANDLE thread;

    split_fn = split_add;
    if (!(thread = CreateThread(NULL, 0x40000, split_stack_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL)))
        FAIL("CreateThread: %lu", GetLastError());
    if (WaitForSingleObject(thread, 10000)) FAIL("the thread does not end");
    CloseHandle(thread);
    if (stack_overflows != 1) FAIL("%ld stack overflows, wanted 1", stack_overflows);
    split_adds(pages, PAGE - 2);
    RemoveVectoredExceptionHandler(veh);
}

/* Split locked operations on pages whose writes are tracked: with a write watch,
 * which has to report both pages, and with code FEX compiled, which has to run
 * as the operation changed it. */
static void split_lock_tracked(void)
{
    BYTE *watched = VirtualAlloc(NULL, 3 * PAGE, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    BYTE *code = new_pages(2 * PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *below = code + PAGE - 6, *above = code + PAGE, *inside = code + 0x10d;
    int i, want_below = 0, want_inside = 0;

    if (!watched) FAIL("VirtualAlloc: %lu", GetLastError());
    for (i = 0; i < 10; i++)
    {
        void *written[3];
        ULONG_PTR count = 3;
        ULONG size;

        if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, watched, 3 * PAGE, written, &count, &size))
            FAIL("GetWriteWatch: %lu", GetLastError());
        __asm__ volatile("lock addl $0x10001, %0" : "+m"(*(DWORD *)(watched + 2 * PAGE - 2)) : : "cc");
        count = 3;
        if (GetWriteWatch(0, watched, 3 * PAGE, written, &count, &size)) FAIL("GetWriteWatch: %lu", GetLastError());
        if (count != 2 || written[0] != watched + PAGE || written[1] != watched + 2 * PAGE)
            FAIL("round %d: %lu pages written, wanted the second and third", i, (unsigned long)count);
    }
    VirtualFree(watched, 0, MEM_RELEASE);

    put_code(below, 0);
    put_code(above, 0);
    put_code(inside, 0);
    set_code(code, 2 * PAGE);
    for (i = 0; i < SPLIT_CODE_ROUNDS; i++)
    {
        int got_below = ((int (*)(void))below)(), got_above = ((int (*)(void))above)();
        int got_inside = ((int (*)(void))inside)();

        if (got_below != want_below || got_above != (i & 0xff) || got_inside != want_inside)
            FAIL("round %d: the code returned %#x, %#x and %#x, wanted %#x, %#x and %#x", i, got_below, got_above,
                 got_inside, want_below, i & 0xff, want_inside);
        /* The highest byte of the first function's value, its ret, the second function's mov and the lowest byte of
         * that one's value */
        __asm__ volatile("lock xorl %1, %0" : "+m"(*(DWORD *)(code + PAGE - 2))
                         : "r"((DWORD)((i & 0xff) ^ ((i + 1) & 0xff)) << 24 | 1) : "cc");
        want_below ^= 0x1000000;
        __asm__ volatile("lock addl $0x10001, %0" : "+m"(*(DWORD *)(inside + 1)) : : "cc");
        want_inside += 0x10001;
    }
}

/* A locked add over a 16-byte boundary, and over a page boundary, to the
 * immediate of an instruction later in its own block. The block must run the
 * new immediate, and the add must take place once. FEX makes such an add in its
 * own code, so the write fault comes from there, not from the block. The calls
 * are more than the faults FEX leaves a page writable after. */
static void split_lock_inline_smc(void)
{
    static const DWORD offsets[] = {0x100, PAGE - 0x10};
    BYTE *pages = new_pages(2 * PAGE, PAGE_EXECUTE_READWRITE);
    unsigned int i, j;

    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
    {
        /* lock addl $1, <the immediate>; nops; mov $0, %eax; ret */
        BYTE *p = pages + offsets[i], *imm = p + 0xe;
#ifdef __x86_64__
        LONG disp = imm - (p + 8);
#else
        LONG disp = (LONG)imm;
#endif

        memset(p, 0x90, 0xd);
        memcpy(p, "\xf0\x83\x05", 3);
        memcpy(p + 3, &disp, 4);
        p[7] = 1;
        put_code(p + 0xd, 0);
    }
    set_code(pages, 2 * PAGE);
    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
    {
        for (j = 1; j <= 300; j++)
        {
            ULONG_PTR ax;
            DWORD stored;

            asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(pages + offsets[i]) : "memory", "cc");
            memcpy(&stored, pages + offsets[i] + 0xe, sizeof(stored));
            if (ax != j || stored != j)
                FAIL("offset %#lx, call %u: ran %lu, stored %lu", offsets[i], j, (unsigned long)ax, stored);
        }
    }
}

/* A write to an RWX page racing a first compile of it, then a call from the
 * writing thread, which must run what it wrote. FEX write-protects the page at
 * the end of the compile, so a write after the compile read the code takes no
 * fault that would drop the block. The write is placed by what a compile takes,
 * and the code fills the page so that a compile takes long enough to hit. Under
 * FEX_SMCCHECKS=full only a write while the compile decodes is lost, about one
 * round in 30, which sets the number of rounds. Each round starts with new bytes
 * in a nop, or the racing call would not compile: FEX kept the block of the
 * round before. Each round ends with a protect to RW: the writes fault at the
 * same address every round, and without it FEX would stop trapping the page
 * after about a hundred and check its code instead (validated_page), and the
 * later rounds would not race a trapped page. */
static void rwx_write_race(void)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE);
    int (*fn)(void) = (void *)page;
    unsigned int range;
    HANDLE thread;
    int i, r;

    /* mov eax, 0; ten one byte nops; the sled; ret */
    fill_page(page, 1);
    put_code(page, 0);
    memset(page + 5, 0x90, 10);
    set_code(page, PAGE);
    range = compile_spins(page);

    thread = CreateThread(NULL, 0, rwx_caller, page, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    for (i = 1; i <= WRITE_ROUNDS; i++)
    {
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        renew_page(page);
        go = i;
        spin_below(range);
        memcpy(page + 1, &i, 4);
        while (done != i) YieldProcessor();
        r = fn();
        if (r != i) FAIL("round %d: the call after the write returned %d", i, r);
        protect(page, PAGE, PAGE_READWRITE);
    }
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
}

static void CALLBACK end_sleep(ULONG_PTR arg)
{
}

/* Runs the queries and protects another process makes in this one. The
 * wineserver gives them, as system APCs, to a thread of this process that
 * waits in the server, and only without one signals a thread, which can be the
 * one that compiles. Wine's waits on events stay in this process, an alertable
 * SleepEx waits in the server. A user APC ends the thread once *arg is set. */
static DWORD WINAPI apc_sleeper(void *arg)
{
    while (!*(volatile LONG *)arg) SleepEx(INFINITE, TRUE);
    return 0;
}

/* The child of cross_process_protect, started as "child <pid> <page> <range>
 * <times>": for CHILD_MS, takes the page of that process away, turn by turn as
 * NOACCESS and as a guard page, and gives it back with new bytes in a nop, each
 * after a spin below <range>. It writes them while the page is not executable,
 * so that no call compiles the page before it has its last protection. At the
 * end it writes the number of protects that took the page away to <times> in
 * that process, followed by the QueryPerformanceCounter values from before and
 * after each of them, of the first PROTECT_TIMES. Returns the exit code. */
static int child_protect(char **argv)
{
    static LONGLONG times[1 + 2 * PROTECT_TIMES];
    DWORD pid = strtoul(argv[2], NULL, 0);
    void *page = (void *)(ULONG_PTR)strtoull(argv[3], NULL, 0);
    unsigned int range = strtoul(argv[4], NULL, 0);
    void *dest = (void *)(ULONG_PTR)strtoull(argv[5], NULL, 0);
    HANDLE process = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION, FALSE, pid);
    DWORD start = GetTickCount(), old;
    LARGE_INTEGER before, after;
    SIZE_T size;
    int i, n = 0;

    if (!process) return 2;
    for (i = 0; GetTickCount() - start < CHILD_MS; i++)
    {
        QueryPerformanceCounter(&before);
        if (!VirtualProtectEx(process, page, PAGE, i % 2 ? PAGE_EXECUTE_READ | PAGE_GUARD : PAGE_NOACCESS, &old))
            return 3;
        QueryPerformanceCounter(&after);
        if (n < PROTECT_TIMES)
        {
            times[1 + 2 * n] = before.QuadPart;
            times[2 + 2 * n] = after.QuadPart;
            n++;
        }
        spin_below(range);
        if (!VirtualProtectEx(process, page, PAGE, PAGE_READWRITE, &old)) return 4;
        if (!WriteProcessMemory(process, (BYTE *)page + RENEW_OFFSET, &i, sizeof(i), &size) || size != sizeof(i)) return 6;
        if (!VirtualProtectEx(process, page, PAGE, PAGE_EXECUTE_READ, &old)) return 7;
        spin_below(range);
    }
    times[0] = n;
    if (!WriteProcessMemory(process, dest, times, (1 + 2 * n) * sizeof(times[0]), &size)
            || size != (1 + 2 * n) * sizeof(times[0]))
        return 5;
    return 0;
}

/* Calls code that goes on over the next pages while a child process takes its
 * first page away and gives it back, and checks that each fault and guard
 * exception is the fetch of an instruction on the page and that the call after
 * the child ends runs. Every call finds the page's code dropped: the first one
 * after the child wrote new bytes compiles it, the later ones take back the
 * block FEX kept. Wine runs the child's protects in apc_sleeper, so the page
 * can go while this thread compiles it. FEX learns of each protect later, when
 * a thread processes the work the child queued, at a syscall or at the start of
 * a compile. It prints how many of the protects that took the page away during
 * the calls it kept the times of began and ended inside a call, whose time is
 * mostly its compile. Under FEX_SMCCHECKS=full without FEX_DISKCACHE=1, where a
 * compile takes longer than a protect of the child, the case fails when none
 * did, as it then checked nothing. With the disk cache most calls load a block
 * instead, and in the other modes a call is shorter than such a protect, so the
 * count stays small there and is only printed. */
static void cross_process_protect(void)
{
    static LONGLONG times[1 + 2 * PROTECT_TIMES], calls[2 * CALL_TIMES];
    const char *smc = getenv("FEX_SMCCHECKS"), *disk_cache = getenv("FEX_DISKCACHE");
    BYTE *page = new_pages(PROTECT_PAGES * PAGE, PAGE_READWRITE);
    void (*fn)(void) = (void *)page;
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    char path[MAX_PATH], cmd[MAX_PATH + 128];
    volatile LONG done_sleeping = 0;
    LONG before, before_guards;
    LARGE_INTEGER call_start, call_end;
    unsigned int range;
    HANDLE waiter;
    DWORD code;
    int n, j, k, first, kept, ncalls = 0, seen = 0, inside = 0;

    for (n = 0; n < PROTECT_PAGES; n++) fill_page(page + n * PAGE, n == PROTECT_PAGES - 1);
    set_code(page, PROTECT_PAGES * PAGE);
    protect(page + PAGE, (PROTECT_PAGES - 1) * PAGE, PAGE_EXECUTE_READ);
    range = compile_spins(page);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    if (!(waiter = CreateThread(NULL, 0, apc_sleeper, (void *)&done_sleeping, 0, NULL)))
        FAIL("CreateThread: %lu", GetLastError());
    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileName: %lu", GetLastError());
    snprintf(cmd, sizeof(cmd), "\"%s\" child %lu %llu %u %llu", path, GetCurrentProcessId(),
             (unsigned long long)(ULONG_PTR)page, range, (unsigned long long)(ULONG_PTR)times);
    if (!CreateProcessA(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcess: %lu", GetLastError());
    while (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT)
    {
        before = faults;
        before_guards = guards;
        /* Drops the compiled code, so no call finds it mapped */
        FlushInstructionCache(GetCurrentProcess(), page, PAGE);
        QueryPerformanceCounter(&call_start);
        fn();
        QueryPerformanceCounter(&call_end);
        calls[2 * (ncalls % CALL_TIMES)] = call_start.QuadPart;
        calls[2 * (ncalls % CALL_TIMES) + 1] = call_end.QuadPart;
        ncalls++;
        if (faults != before && (fault_code != AV || fault_info0 != FETCH || fault_info1 != fault_pc))
            FAIL("fault %#lx, [0]=%p [1]=%p pc %p, wanted a fetch fault", fault_code, (void *)fault_info0,
                 (void *)fault_info1, (void *)fault_pc);
        if (guards != before_guards && (guard_info0 != FETCH || guard_info1 != guard_pc
                || guard_pc < (ULONG_PTR)page || guard_pc >= (ULONG_PTR)page + PAGE))
            FAIL("guard exception [0]=%p [1]=%p pc %p, wanted the fetch of an instruction on %p",
                 (void *)guard_info0, (void *)guard_info1, (void *)guard_pc, page);
    }
    if (!GetExitCodeProcess(pi.hProcess, &code) || code) FAIL("the child exited with %lu", code);
    before = faults;
    fn();
    if (faults != before) FAIL("the call after the child faulted, [0]=%p [1]=%p", (void *)fault_info0,
                               (void *)fault_info1);
    /* The calls of the ring from the oldest one on. Both lists are in time
     * order and the calls do not overlap: the call a protect can lie in is the
     * last one that began before it. Only the protects after the oldest call
     * kept count. */
    n = (int)times[0];
    first = ncalls > CALL_TIMES ? ncalls % CALL_TIMES : 0;
    kept = ncalls > CALL_TIMES ? CALL_TIMES : ncalls;
#define CALL_AT(j) (calls + 2 * ((first + (j)) % CALL_TIMES))
    for (k = 0, j = 0; k < n && kept; k++)
    {
        if (times[1 + 2 * k] <= CALL_AT(0)[0]) continue;
        seen++;
        while (j + 1 < kept && CALL_AT(j + 1)[0] < times[1 + 2 * k]) j++;
        inside += times[2 + 2 * k] < CALL_AT(j)[1];
    }
#undef CALL_AT
    printf("wine-build smoke test: %s cross_process_protect %d of %d protects that took the page away during the"
           " last %d calls ran inside a call\n", ARCH, inside, seen, kept);
    if (!inside && smc && !strcmp(smc, "full") && !(disk_cache && !strcmp(disk_cache, "1")))
        FAIL("no protect of the child ran inside a call");
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    done_sleeping = 1;
    if (!QueueUserAPC(end_sleep, waiter, 0)) FAIL("QueueUserAPC: %lu", GetLastError());
    WaitForSingleObject(waiter, INFINITE);
    CloseHandle(waiter);
}

/* The sled of cross_process_write_race with index i */
static BYTE *race_sled(BYTE *sleds, int i)
{
    return sleds + (SIZE_T)i * WRITE_RACE_SIZE;
}

/* Eight 15 byte nops, mov eax, value, ten one byte nops, adds addps xmm1, xmm2,
 * which take a compile longer than nops, and ret. The mov is past the bytes by
 * which FEX's disk cache looks up anonymous code, about 64, so all sleds have
 * one disk cache key, and the block stays below FEX's 5000 instructions. */
static void race_fill(BYTE *p, int value, int adds)
{
    static const BYTE nop15[15] = {0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x0f, 0x1f, 0x84,
                                   0x00, 0x00, 0x00, 0x00, 0x00};
    static const BYTE addps[3] = {0x0f, 0x58, 0xca};
    int i;

    memset(p, 0xcc, WRITE_RACE_SIZE);
    for (i = 0; i < WRITE_RACE_MOV; i += 15) memcpy(p + i, nop15, 15);
    p[WRITE_RACE_MOV] = 0xb8;
    memcpy(p + WRITE_RACE_MOV + 1, &value, sizeof(value));
    memset(p + WRITE_RACE_MOV + 5, 0x90, 10);
    p += WRITE_RACE_MOV + 15;
    for (i = 0; i < adds; i++, p += 3) memcpy(p, addps, 3);
    *p = 0xc3;
}

/* The child of cross_process_write_race, started as "write_child <pid> <sleds>
 * <range> <times>": in each round, once that process signals, writes 2 * i + 1
 * over the mov's immediate in sled i of the round, in every other round after a
 * spin below <range> and in the others at once, the earliest the write can
 * come, stores the QueryPerformanceCounter values from before and after the
 * write at <times> in that process, 2 per round, and signals back, until that
 * process signals the end. It makes the page PAGE_EXECUTE_READWRITE for the
 * write and gives it back PAGE_EXECUTE_READ, as kernelbase's WriteProcessMemory
 * does for such a page but without its cross-process notices of the protects,
 * so that only the write itself is between the two values. Returns the exit
 * code. */
static int write_child(char **argv)
{
    DWORD pid = strtoul(argv[2], NULL, 0);
    BYTE *sleds = (BYTE *)(ULONG_PTR)strtoull(argv[3], NULL, 0);
    unsigned int range = strtoul(argv[4], NULL, 0);
    LONGLONG *times = (LONGLONG *)(ULONG_PTR)strtoull(argv[5], NULL, 0);
    LARGE_INTEGER before, after;
    LONGLONG pair[2];
    HANDLE process, turn, end, written, waits[3];
    char name[64];
    SIZE_T size;
    DWORD old, wait;
    BYTE *addr;
    int i, value;

    process = OpenProcess(PROCESS_VM_WRITE | PROCESS_VM_OPERATION | PROCESS_QUERY_INFORMATION | SYNCHRONIZE,
                          FALSE, pid);
    if (!process) return 2;
    snprintf(name, sizeof(name), "fex-smoke-turn-%lu", pid);
    if (!(turn = OpenEventA(SYNCHRONIZE, FALSE, name))) return 3;
    snprintf(name, sizeof(name), "fex-smoke-end-%lu", pid);
    if (!(end = OpenEventA(SYNCHRONIZE, FALSE, name))) return 3;
    snprintf(name, sizeof(name), "fex-smoke-written-%lu", pid);
    if (!(written = OpenEventA(EVENT_MODIFY_STATE, FALSE, name))) return 3;
    waits[0] = turn;
    waits[1] = end;
    waits[2] = process;
    for (i = WRITE_RACE_SLEDS; i < WRITE_RACE_SLEDS + WRITE_RACE_MAX_ROUNDS; i++)
    {
        /* Ends with that process, which a failed round ends */
        wait = WaitForMultipleObjects(3, waits, FALSE, 20000);
        if (wait == WAIT_OBJECT_0 + 1) return 0;
        if (wait != WAIT_OBJECT_0) return 4;
        if (i % 2) spin_below(range);
        value = 2 * i + 1;
        addr = race_sled(sleds, i) + WRITE_RACE_MOV + 1;
        if (!VirtualProtectEx(process, addr, sizeof(value), PAGE_EXECUTE_READWRITE, &old)) return 7;
        QueryPerformanceCounter(&before);
        if (!WriteProcessMemory(process, addr, &value, sizeof(value), &size) || size != sizeof(value)) return 5;
        QueryPerformanceCounter(&after);
        if (!VirtualProtectEx(process, addr, sizeof(value), old, &old)) return 8;
        pair[0] = before.QuadPart;
        pair[1] = after.QuadPart;
        if (!WriteProcessMemory(process, times + 2 * (i - WRITE_RACE_SLEDS), pair, sizeof(pair), &size)
                || size != sizeof(pair))
            return 6;
        SetEvent(written);
    }
    return 0;
}

static int compare_times(const void *a, const void *b)
{
    LONGLONG x = *(const LONGLONG *)a, y = *(const LONGLONG *)b;

    return x < y ? -1 : x > y;
}

/* A child changes code on PAGE_EXECUTE_READ pages of this process with
 * WriteProcessMemory while this process compiles it, and the call after the
 * write must run what it wrote. The write takes no fault here, and the
 * instruction cache flush kernelbase queues for it drops the block once its
 * compile is done. Each round compiles a sled of its own, as the disk cache
 * would load the block of an earlier round instead. The child spins below what
 * half the first compiles of a sled took before it writes in every other round
 * and writes at once in the others, and apc_sleeper runs its protects
 * meanwhile, so a write can land in the compile after it decoded the mov. The
 * disk cache must then not keep the block under the bytes as they are after
 * the write: the call after the write would load it and return the old value.
 * A write counts as landed in the call when it began after the call began and
 * ended before it returned, and the call returned the old value, so its compile
 * read the mov before the write; under FEX_SMCCHECKS=full the block checks its
 * code when it runs and is compiled again, so there the times alone count. The
 * child's wake and protect come before the write, which puts even a write at
 * once past the decode of the mov.
 * With FEX_DISKCACHE=1 the case races on until a write has landed, within
 * WRITE_RACE_MAX_ROUNDS and WRITE_RACE_SECONDS, and fails when none did, as it
 * then checked nothing. It prints how many did in how many rounds and seconds,
 * the compile time and what the writes took. */
static void cross_process_write_race(void)
{
    static LONGLONG times[2 * WRITE_RACE_MAX_ROUNDS], took[WRITE_RACE_MAX_ROUNDS];
    const int count = WRITE_RACE_SLEDS + WRITE_RACE_MAX_ROUNDS;
    BYTE *sleds = new_pages((SIZE_T)count * WRITE_RACE_SIZE, PAGE_READWRITE);
    const char *disk_cache = getenv("FEX_DISKCACHE"), *smc = getenv("FEX_SMCCHECKS");
    const int full = smc && !strcmp(smc, "full"), cached = disk_cache && !strcmp(disk_cache, "1");
    HANDLE waiter, turn, end, written, waits[2];
    STARTUPINFOA si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    char path[MAX_PATH], cmd[MAX_PATH + 128], name[64];
    double compile_time = 1e9, elapsed, ms;
    LARGE_INTEGER start, race_start, call_start, call_end, freq;
    volatile LONG done_sleeping = 0;
    unsigned int range;
    int i, k, r, in_call, rounds, landed = 0;
    DWORD code;

    for (i = 0; i < count; i++)
        race_fill(race_sled(sleds, i), 2 * i, full ? WRITE_RACE_ADDS_FULL : WRITE_RACE_ADDS);
    protect(sleds, (SIZE_T)count * WRITE_RACE_SIZE, PAGE_EXECUTE_READ);
    set_code(sleds, (SIZE_T)count * WRITE_RACE_SIZE);

    for (i = 0; i < WRITE_RACE_SLEDS; i++)
    {
        int (*fn)(void) = (void *)race_sled(sleds, i);

        QueryPerformanceCounter(&start);
        r = fn();
        elapsed = seconds_since(start);
        if (r != 2 * i) FAIL("sled %d returned %d, wanted %d", i, r, 2 * i);
        if (elapsed < compile_time) compile_time = elapsed;
    }
    QueryPerformanceCounter(&start);
    spin(1000000);
    range = (unsigned int)(compile_time / 2 / (seconds_since(start) / 1000000)) + 1;

    snprintf(name, sizeof(name), "fex-smoke-turn-%lu", GetCurrentProcessId());
    if (!(turn = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-end-%lu", GetCurrentProcessId());
    if (!(end = CreateEventA(NULL, TRUE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-written-%lu", GetCurrentProcessId());
    if (!(written = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    if (!(waiter = CreateThread(NULL, 0, apc_sleeper, (void *)&done_sleeping, 0, NULL)))
        FAIL("CreateThread: %lu", GetLastError());
    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileName: %lu", GetLastError());
    snprintf(cmd, sizeof(cmd), "\"%s\" write_child %lu %llu %u %llu", path, GetCurrentProcessId(),
             (unsigned long long)(ULONG_PTR)sleds, range, (unsigned long long)(ULONG_PTR)times);
    if (!CreateProcessA(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        FAIL("CreateProcess: %lu", GetLastError());
    waits[0] = written;
    waits[1] = pi.hProcess;
    QueryPerformanceFrequency(&freq);
    ms = 1000.0 / freq.QuadPart;
    QueryPerformanceCounter(&race_start);
    for (i = WRITE_RACE_SLEDS; i < count; i++)
    {
        int (*fn)(void) = (void *)race_sled(sleds, i);

        k = i - WRITE_RACE_SLEDS;
        if (k >= WRITE_RACE_ROUNDS && (landed || !cached || seconds_since(race_start) > WRITE_RACE_SECONDS)) break;
        QueryPerformanceCounter(&call_start);
        SetEvent(turn);
        r = fn();
        QueryPerformanceCounter(&call_end);
        if (WaitForMultipleObjects(2, waits, FALSE, 20000) != WAIT_OBJECT_0) FAIL("round %d: the child did not write", i);
        in_call = times[2 * k] > call_start.QuadPart && times[2 * k + 1] < call_end.QuadPart && (full || r == 2 * i);
        landed += in_call;
        took[k] = times[2 * k + 1] - times[2 * k];
        compile_new_code();
        if ((r = fn()) != 2 * i + 1)
            FAIL("round %d: the call after the child's write returned %d, wanted %d; the write ran %.2f to %.2f ms"
                 " into a call of %.2f ms, %d of %d writes so far landed in the call", i, r, 2 * i + 1,
                 (times[2 * k] - call_start.QuadPart) * ms, (times[2 * k + 1] - call_start.QuadPart) * ms,
                 (call_end.QuadPart - call_start.QuadPart) * ms, landed, k + 1);
    }
    rounds = i - WRITE_RACE_SLEDS;
    elapsed = seconds_since(race_start);
    SetEvent(end);
    if (WaitForSingleObject(pi.hProcess, 20000)) FAIL("the child did not end");
    if (!GetExitCodeProcess(pi.hProcess, &code) || code) FAIL("the child exited with %lu", code);
    qsort(took, rounds, sizeof(took[0]), compare_times);
    printf("wine-build smoke test: %s cross_process_write_race %d of %d writes landed in the call in %.2f s, compile"
           " %.2f ms, writes took %.2f to %.2f ms, median %.2f\n", ARCH, landed, rounds, elapsed,
           compile_time * 1000, took[0] * ms, took[rounds - 1] * ms, took[rounds / 2] * ms);
    if (!landed && cached) FAIL("no write of the child landed in a call in %d rounds", rounds);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(turn);
    CloseHandle(end);
    CloseHandle(written);
    done_sleeping = 1;
    if (!QueueUserAPC(end_sleep, waiter, 0)) FAIL("QueueUserAPC: %lu", GetLastError());
    WaitForSingleObject(waiter, INFINITE);
    CloseHandle(waiter);
}

/* movq (%eax), %mm0; paddd %mm0, %mm0; adds addps xmm1, xmm2, which take a
 * compile longer; mov %al, (%ecx); movq %mm0, (%edx); emms; ret. The same bytes
 * in both modes. Each sled gets its own count of addps, so that the disk cache
 * loads no block of another sled: in 64-bit code it leaves patchable
 * immediates out of the hash of the code, so an immediate cannot tell the sleds
 * apart, while a different length of code can. */
static void mmx_fill(BYTE *p, int adds)
{
    static const BYTE head[6] = {0x0f, 0x6f, 0x00, 0x0f, 0xfe, 0xc0};
    static const BYTE tail[8] = {0x88, 0x01, 0x0f, 0x7f, 0x02, 0x0f, 0x77, 0xc3};
    static const BYTE addps[3] = {0x0f, 0x58, 0xca};
    int i;

    memset(p, 0xcc, WRITE_RACE_SIZE);
    memcpy(p, head, sizeof(head));
    p += sizeof(head);
    for (i = 0; i < adds; i++, p += 3) memcpy(p, addps, 3);
    memcpy(p, tail, sizeof(tail));
}

static const LONGLONG mmx_in = 0x0000000300000005ll, mmx_want = 0x000000060000000all;

/* Calls a sled of mmx_fill with %mm0 cleared, which stores to *target and
 * returns its %mm0 in *result */
static void mmx_call(BYTE *code, BYTE *target, LONGLONG *result)
{
    asm volatile("pxor %%mm0, %%mm0\n\tcall *%[fn]"
                 : : [fn] "r"(code), "a"(&mmx_in), "c"(target), "d"(result) : "memory", "cc", "xmm1", "mm0");
}

static BYTE *volatile mmx_code;
static volatile LONGLONG mmx_start, mmx_end;

/* Calls mmx_code for each round, storing to a byte of its own, and keeps the
 * times of the last call */
static DWORD WINAPI mmx_caller(void *arg)
{
    LARGE_INTEGER start, end;
    LONGLONG result;
    BYTE byte;
    LONG seen = 0;

    while (!stop)
    {
        if (go == seen)
        {
            YieldProcessor();
            continue;
        }
        seen = go;
        QueryPerformanceCounter(&start);
        mmx_call(mmx_code, &byte, &result);
        QueryPerformanceCounter(&end);
        mmx_start = start.QuadPart;
        mmx_end = end.QuadPart;
        if (result != mmx_want) mmx_end = 0;
        done = seen;
    }
    return 0;
}

/* A PAGE_EXECUTE_READ sled that another thread compiles while this one makes it
 * PAGE_EXECUTE_READWRITE, placed by what a compile takes. The compile keeps the
 * code it generated for a read-only range, which keeps %mm0 in a host register
 * until the end of the block. Then this thread calls the sled again, now
 * writable, with a store into the sled's own page, which FEX handles by running
 * the block again from the store with the guest state of the context. The
 * disk cache must not have kept the first block under the writable protection:
 * the call would load it and return %mm0 as it was before the block. With
 * FEX_DISKCACHE=1 the case fails when no protect began during a compile, as it
 * then checked nothing. It prints how many did. */
static void rx_to_rwx_race(void)
{
    const int count = WRITE_RACE_SLEDS + WRITE_RACE_ROUNDS;
    BYTE *sleds = new_pages((SIZE_T)count * WRITE_RACE_SIZE, PAGE_READWRITE);
    const char *disk_cache = getenv("FEX_DISKCACHE"), *smc = getenv("FEX_SMCCHECKS");
    double compile_time = 1e9, elapsed, ms;
    LARGE_INTEGER start, protect_start, freq;
    LONGLONG result;
    unsigned int range;
    HANDLE thread;
    BYTE byte;
    int i, in_call, landed = 0;

    for (i = 0; i < count; i++)
        mmx_fill(race_sled(sleds, i), (smc && !strcmp(smc, "full") ? WRITE_RACE_ADDS_FULL : WRITE_RACE_ADDS) + i);
    protect(sleds, (SIZE_T)count * WRITE_RACE_SIZE, PAGE_EXECUTE_READ);
    set_code(sleds, (SIZE_T)count * WRITE_RACE_SIZE);
    for (i = 0; i < WRITE_RACE_SLEDS; i++)
    {
        QueryPerformanceCounter(&start);
        mmx_call(race_sled(sleds, i), &byte, &result);
        elapsed = seconds_since(start);
        if (result != mmx_want) FAIL("sled %d returned %#llx, wanted %#llx", i, result, mmx_want);
        if (elapsed < compile_time) compile_time = elapsed;
    }
    QueryPerformanceCounter(&start);
    spin(1000000);
    range = (unsigned int)(compile_time / (seconds_since(start) / 1000000)) + 1;

    QueryPerformanceFrequency(&freq);
    ms = 1000.0 / freq.QuadPart;
    if (!(thread = CreateThread(NULL, 0, mmx_caller, NULL, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    for (i = WRITE_RACE_SLEDS; i < count; i++)
    {
        BYTE *sled = race_sled(sleds, i);

        mmx_code = sled;
        go = i;
        spin_below(range);
        QueryPerformanceCounter(&protect_start);
        protect(sled, WRITE_RACE_SIZE, PAGE_EXECUTE_READWRITE);
        while (done != i) YieldProcessor();
        if (!mmx_end) FAIL("round %d: the first call returned the wrong value", i);
        in_call = protect_start.QuadPart > mmx_start && protect_start.QuadPart < mmx_end;
        landed += in_call;
        FlushInstructionCache(GetCurrentProcess(), sled, WRITE_RACE_SIZE);
        mmx_call(sled, sled + WRITE_RACE_SIZE - 1, &result);
        if (result != mmx_want)
            FAIL("round %d: the call after the protect returned %#llx, wanted %#llx; the protect began %.2f ms"
                 " into a call of %.2f ms, %d protects so far began in the call", i, result, mmx_want,
                 (protect_start.QuadPart - mmx_start) * ms, (mmx_end - mmx_start) * ms, landed);
    }
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    printf("wine-build smoke test: %s rx_to_rwx_race %d of %d protects began in the call, compile %.2f ms\n",
           ARCH, landed, WRITE_RACE_ROUNDS, compile_time * 1000);
    if (!landed && disk_cache && !strcmp(disk_cache, "1")) FAIL("no protect began during a call");
}

/* The x87 cases compute 12 as (1 + 3) * 3 on the x87 stack, or load it, then
 * run an instruction that faults on a PAGE_NOACCESS page, which x87_handler
 * skips, and pop the 12. The instructions before the fault are in the same
 * block, so they have not written the x87 state back yet. Each case runs with
 * the precision control as found and with 24 bits, which FEX's reduced
 * precision runs in another copy of the block. The registers must be empty
 * again afterwards. */
static const float x87_three = 3.0f;
static const float x87_twelve_single = 12.0f;
static const double x87_twelve_double = 12.0;
static const LONGLONG x87_twelve_int = 12;
static volatile ULONG_PTR x87_bad;
static volatile LONG x87_faults;

/* In front of handler. The faulting instructions, fadds, fstps, fstpl, fistpl
 * and fistpll of (%eax), are two bytes long in both modes. */
static LONG CALLBACK x87_handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    const BYTE *pc = (const BYTE *)(ULONG_PTR)CTX_PC(e->ContextRecord);

    if (r->ExceptionCode != AV || r->NumberParameters < 2 || !x87_bad || r->ExceptionInformation[1] != x87_bad)
        return EXCEPTION_CONTINUE_SEARCH;
    /* An x87 instruction with the operand (%eax) */
    if ((pc[0] & 0xf8) != 0xd8 || (pc[1] & 0xc7) != 0)
        FAIL("fault reported at %p, which holds %02x %02x, not the x87 instruction", pc, pc[0], pc[1]);
    InterlockedIncrement(&x87_faults);
    CTX_PC(e->ContextRecord) += 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

#define X87_TWELVE "fld1\n\tfadds %[three]\n\tfmuls %[three]\n\t"
#define X87_OPERANDS                                                                                      \
    : [r] "=m"(r)                                                                                         \
    : [three] "m"(x87_three), [twelve_single] "m"(x87_twelve_single), [twelve_double] "m"(x87_twelve_double), \
      [twelve_int] "m"(x87_twelve_int), [bad] "a"(bad)                                                    \
    : "memory"

/* The pushes and the arithmetic before the fault are in its block */
static double __attribute__((noinline)) x87_mid_block(const float *bad)
{
    double r;

    asm volatile(X87_TWELVE "fadds (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

/* Two values on the stack at the fault, 4 from an instruction before the one
 * that pushed the 3 */
static double __attribute__((noinline)) x87_two_values(const float *bad)
{
    double r;

    asm volatile("fld1\n\tfadds %[three]\n\tflds %[three]\n\tfadds (%[bad])\n\tfmulp\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

/* The faulting instruction is the last use of the 12, as a 32-bit float, a
 * 64-bit float or an integer */
static double __attribute__((noinline)) x87_store_pop(const float *bad)
{
    double r;

    asm volatile(X87_TWELVE "fstps (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

static double __attribute__((noinline)) x87_store_pop_double(const float *bad)
{
    double r;

    asm volatile(X87_TWELVE "fstpl (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

static double __attribute__((noinline)) x87_store_pop_int(const float *bad)
{
    double r;

    asm volatile(X87_TWELVE "fistpl (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

/* The 12 is the operand of the load, which the store that faults would store
 * unchanged, as a 32-bit float, a 64-bit float or a 64-bit integer */
static double __attribute__((noinline)) x87_operand_single(const float *bad)
{
    double r;

    asm volatile("flds %[twelve_single]\n\tfstps (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

static double __attribute__((noinline)) x87_operand_double(const float *bad)
{
    double r;

    asm volatile("fldl %[twelve_double]\n\tfstpl (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

static double __attribute__((noinline)) x87_operand_int(const float *bad)
{
    double r;

    asm volatile("fildll %[twelve_int]\n\tfistpll (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

/* The fault starts a block, which works without FEX keeping a record */
static double __attribute__((noinline)) x87_block_start(const float *bad)
{
    double r;

    asm volatile(X87_TWELVE "jmp 1f\n1:\n\tfadds (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

/* The fmuls reads a register of the block before, which FEX does on its slow
 * path */
static double __attribute__((noinline)) x87_live_in(const float *bad)
{
    double r;

    asm volatile("fld1\n\tfadds %[three]\n\tjmp 1f\n1:\n\tfmuls %[three]\n\tfadds (%[bad])\n\tfstpl %[r]" X87_OPERANDS);
    return r;
}

static void x87_check(const char *what, double (*fn)(const float *), WORD fcw)
{
    BYTE area[512 + 16];
    BYTE *fx = (BYTE *)(((ULONG_PTR)area + 15) & ~(ULONG_PTR)15);
    WORD old_fcw, fsw;
    /* In memory before the fxsave, not in ST0 */
    volatile double r;

    x87_faults = 0;
    asm volatile("fnstcw %0\n\tfldcw %1" : "=m"(old_fcw) : "m"(fcw));
    r = fn((const float *)x87_bad);
    asm volatile("fxsave %0" : "=m"(*(BYTE (*)[512])fx));
    asm volatile("fldcw %0" : : "m"(old_fcw));
    memcpy(&fsw, fx + 2, sizeof(fsw));
    if (x87_faults != 1) FAIL("%s, FCW %#x: %ld faults, wanted 1", what, fcw, x87_faults);
    if (r != 12.0 || (fsw & 0x3800) || fx[4])
        FAIL("%s, FCW %#x: got %g with TOP %d and tags %#x, wanted 12 with TOP 0 and no tags", what, fcw, r,
             (fsw >> 11) & 7, fx[4]);
}

static void x87_fault(void)
{
    static const struct
    {
        const char *name;
        double (*fn)(const float *);
    } x87_cases[] =
    {
        {"fault in the middle of a block", x87_mid_block},
        {"fault with two values on the stack", x87_two_values},
        {"fault in a store that pops", x87_store_pop},
        {"fault in a 64-bit store that pops", x87_store_pop_double},
        {"fault in an integer store that pops", x87_store_pop_int},
        {"fault in a store of a loaded 32-bit float", x87_operand_single},
        {"fault in a store of a loaded 64-bit float", x87_operand_double},
        {"fault in a store of a loaded 64-bit integer", x87_operand_int},
        {"fault at the start of a block", x87_block_start},
        {"fault after a value from the block before", x87_live_in},
    };
    void *veh = AddVectoredExceptionHandler(1, x87_handler);
    WORD fcw;
    size_t i;

    x87_bad = (ULONG_PTR)new_pages(PAGE, PAGE_NOACCESS);
    asm volatile("fnstcw %0" : "=m"(fcw));
    for (i = 0; i < sizeof(x87_cases) / sizeof(x87_cases[0]); i++)
    {
        x87_check(x87_cases[i].name, x87_cases[i].fn, fcw);
        x87_check(x87_cases[i].name, x87_cases[i].fn, fcw & ~0x300);
    }
    x87_bad = 0;
    RemoveVectoredExceptionHandler(veh);
}

/* The x87_context cases read and change the x87 registers in a context, which
 * has them from ST(0) on as 80-bit floats. FEX keeps them by physical number
 * and, with reduced precision, as 64-bit floats. The three registers in use
 * hold 3, 2 and 1. x87_context_handler skips the faulting instruction, a
 * two-byte mov from (%eax). A call ends FEX's block. */
#define X87_THREE_TWO_ONE "fld1\n\tfld1\n\tfadd %%st(1), %%st\n\tfld1\n\tfadd %%st(1), %%st\n\t"
#define X87_FAULT "movl (%[bad]), %%ecx\n\t"
#define X87_END_BLOCK "call 9f\n\tjmp 8f\n\t9:\n\tret\n\t8:\n\t"

static const BYTE x87_ext[3][10] =
{
    {0, 0, 0, 0, 0, 0, 0, 0xc0, 0x00, 0x40},
    {0, 0, 0, 0, 0, 0, 0, 0x80, 0x00, 0x40},
    {0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f},
};
static const BYTE x87_ext_five[10] = {0, 0, 0, 0, 0, 0, 0, 0xa0, 0x01, 0x40};
static enum {X87_READ, X87_CHANGE, X87_OVERWRITE} x87_action;
static CONTEXT __attribute__((aligned(16))) x87_seen;

static XSAVE_FORMAT *x87_registers(CONTEXT *c)
{
#ifdef __x86_64__
    return (XSAVE_FORMAT *)&c->FltSave;
#else
    return (XSAVE_FORMAT *)c->ExtendedRegisters;
#endif
}

/* Gives every register another value and leaves TOP, the tags and the control
 * word alone, as any code a handler runs may do */
static void x87_overwrite(void)
{
    BYTE __attribute__((aligned(16))) fx[512];
    int i;

    asm volatile("fxsave %0" : "=m"(fx));
    for (i = 0; i < 8; i++) memcpy(fx + 32 + 16 * i, x87_ext_five, sizeof(x87_ext_five));
    asm volatile("fxrstor %0" : : "m"(fx));
}

static LONG CALLBACK x87_context_handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;

    if (r->ExceptionCode != AV || r->NumberParameters < 2 || !x87_bad || r->ExceptionInformation[1] != x87_bad)
        return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement(&x87_faults);
    x87_seen = *e->ContextRecord;
    if (x87_action == X87_CHANGE)
        memcpy(&x87_registers(e->ContextRecord)->FloatRegisters[0], x87_ext_five, sizeof(x87_ext_five));
    else if (x87_action == X87_OVERWRITE)
        x87_overwrite();
    CTX_PC(e->ContextRecord) += 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void x87_check_registers(const char *what, CONTEXT *c)
{
    const XSAVE_FORMAT *fx = x87_registers(c);
    int i;

    for (i = 0; i < 3; i++)
    {
        const BYTE *reg = (const BYTE *)&fx->FloatRegisters[i];

        if (memcmp(reg, x87_ext[i], 10))
            FAIL("%s: ST(%d) is %02x%02x %02x%02x%02x%02x%02x%02x%02x%02x, wanted %d", what, i, reg[9], reg[8], reg[7],
                 reg[6], reg[5], reg[4], reg[3], reg[2], reg[1], reg[0], 3 - i);
#ifdef __i386__
        if (memcmp(c->FloatSave.RegisterArea + 10 * i, x87_ext[i], 10))
            FAIL("%s: ST(%d) differs in FloatSave", what, i);
#endif
    }
#ifdef __i386__
    /* Physical registers 5 to 7 are valid, the others are empty */
    if ((WORD)c->FloatSave.TagWord != 0x3ff) FAIL("%s: tag word %#lx in FloatSave", what, c->FloatSave.TagWord);
#endif
}

static void x87_context_fault(int action)
{
    x87_action = action;
    x87_faults = 0;
    if (!x87_bad) x87_bad = (ULONG_PTR)new_pages(PAGE, PAGE_NOACCESS);
}

/* A handler reads 3, 2 and 1 */
static void x87_context_read(void)
{
    void *veh = AddVectoredExceptionHandler(1, x87_context_handler);
    double st[3];
    WORD fsw;

    x87_context_fault(X87_READ);
    asm volatile(X87_THREE_TWO_ONE X87_FAULT "fstpl %0\n\tfstpl %1\n\tfstpl %2"
                 : "=m"(st[0]), "=m"(st[1]), "=m"(st[2]) : [bad] "a"(x87_bad) : "ecx", "memory");
    x87_bad = 0;
    RemoveVectoredExceptionHandler(veh);
    if (x87_faults != 1) FAIL("%ld faults, wanted 1", x87_faults);
    x87_check_registers("handler", &x87_seen);
    fsw = x87_registers(&x87_seen)->StatusWord;
    if ((fsw >> 11 & 7) != 5 || x87_registers(&x87_seen)->TagWord != 0xe0)
        FAIL("handler: TOP %d and tags %#x, wanted 5 and 0xe0", fsw >> 11 & 7, x87_registers(&x87_seen)->TagWord);
    if (st[0] != 3.0 || st[1] != 2.0 || st[2] != 1.0) FAIL("after the fault: %g %g %g, wanted 3 2 1", st[0], st[1], st[2]);
}

/* A handler makes ST(0) a 5 */
static void x87_context_write(void)
{
    void *veh = AddVectoredExceptionHandler(1, x87_context_handler);
    double st[3];

    x87_context_fault(X87_CHANGE);
    asm volatile(X87_THREE_TWO_ONE X87_FAULT "fstpl %0\n\tfstpl %1\n\tfstpl %2"
                 : "=m"(st[0]), "=m"(st[1]), "=m"(st[2]) : [bad] "a"(x87_bad) : "ecx", "memory");
    x87_bad = 0;
    RemoveVectoredExceptionHandler(veh);
    if (x87_faults != 1) FAIL("%ld faults, wanted 1", x87_faults);
    if (st[0] != 5.0 || st[1] != 2.0 || st[2] != 1.0) FAIL("got %g %g %g, wanted 5 2 1", st[0], st[1], st[2]);
}

static volatile LONG x87_spinning;

static DWORD WINAPI x87_spinner(void *arg)
{
    asm volatile(X87_THREE_TWO_ONE "movl $1, %0\n\t1:\n\tpause\n\tcmpl $1, %0\n\tje 1b\n\t"
                 "fstp %%st(0)\n\tfstp %%st(0)\n\tfstp %%st(0)" : "+m"(x87_spinning) : : "memory");
    return 0;
}

/* GetThreadContext of a thread that spins with 3, 2 and 1. On x86_64 the
 * context comes by way of an ARM64EC one, which has the registers, but no x87
 * status and tag words. */
static void x87_context_thread(void)
{
    CONTEXT __attribute__((aligned(16))) c;
    HANDLE thread;

    x87_spinning = 0;
    if (!(thread = CreateThread(NULL, 0, x87_spinner, NULL, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    while (!x87_spinning) Sleep(1);
    if (SuspendThread(thread) == ~0u) FAIL("SuspendThread: %lu", GetLastError());
    memset(&c, 0, sizeof(c));
    c.ContextFlags = CONTEXT_FULL | CONTEXT_FLOATING_POINT;
#ifdef __i386__
    c.ContextFlags |= CONTEXT_EXTENDED_REGISTERS;
#endif
    if (!GetThreadContext(thread, &c)) FAIL("GetThreadContext: %lu", GetLastError());
    x87_spinning = 2;
    ResumeThread(thread);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    x87_check_registers("GetThreadContext", &c);
}

/* A handler that changes nothing in the context leaves the registers as they
 * were, whatever its own code does to them: an integer a 64-bit float can't
 * hold, a NaN, the smallest denormal, -infinity, -0 and the empty registers,
 * then MMX contents, two of which look like a NaN and an infinity. The values
 * are loaded in a block before the one that faults: within one, FEX writes MMX
 * registers and such an integer to its state only at the end. */
static void x87_context_keep(void)
{
    static const LONGLONG integer = (1ll << 53) + 1;
    static const ULONGLONG values[4] = {0x7ff8dead0000beefull, 1, 0xfff0000000000000ull, 0x8000000000000000ull};
    static const ULONGLONG mmx[4] = {0xc000000000000000ull, 0x8000000000000000ull, 0xff000000ff000000ull, 0x0123456789abcdefull};
    void *veh = AddVectoredExceptionHandler(1, x87_context_handler);
    BYTE __attribute__((aligned(16))) before[512], after[512];
    ULONGLONG got[4];
    LONGLONG stored = 0;
    WORD fcw;
    int i;

    memset(before, 0, sizeof(before));
    memset(after, 0, sizeof(after));
    x87_context_fault(X87_OVERWRITE);
    asm volatile("fnstcw %[fcw]\n\tfildll %[integer]\n\tfldl %[v0]\n\tfldl %[v1]\n\tfldl %[v2]\n\tfldl %[v3]\n\t"
                 "fxsave %[before]\n\t" X87_END_BLOCK X87_FAULT "fxsave %[after]\n\t"
                 "fstp %%st(0)\n\tfstp %%st(0)\n\tfstp %%st(0)\n\tfstp %%st(0)\n\tfistpll %[stored]\n\t"
                 "fnclex\n\tfldcw %[fcw]"
                 : [before] "=m"(before), [after] "=m"(after), [stored] "=m"(stored), [fcw] "=m"(fcw)
                 : [integer] "m"(integer), [v0] "m"(values[0]), [v1] "m"(values[1]), [v2] "m"(values[2]),
                   [v3] "m"(values[3]), [bad] "a"(x87_bad)
                 : "ecx", "memory");
    if (x87_faults != 1) FAIL("%ld faults, wanted 1", x87_faults);
    if (stored != integer) FAIL("the integer came back as %lld, wanted %lld", stored, integer);
    if (memcmp(before, after, 5)) FAIL("the control, status or tag word changed");
    for (i = 0; i < 8; i++)
    {
        const BYTE *b = before + 32 + 16 * i, *a = after + 32 + 16 * i;

        if (memcmp(b, a, 10))
            FAIL("ST(%d) was %04x %016llx, is %04x %016llx", i, *(const WORD *)(b + 8), *(const ULONGLONG *)b,
                 *(const WORD *)(a + 8), *(const ULONGLONG *)a);
    }

    x87_faults = 0;
    asm volatile("movq %[m0], %%mm0\n\tmovq %[m1], %%mm1\n\tmovq %[m2], %%mm2\n\tmovq %[m3], %%mm7\n\t" X87_END_BLOCK X87_FAULT
                 "movq %%mm0, %[g0]\n\tmovq %%mm1, %[g1]\n\tmovq %%mm2, %[g2]\n\tmovq %%mm7, %[g3]\n\temms"
                 : [g0] "=m"(got[0]), [g1] "=m"(got[1]), [g2] "=m"(got[2]), [g3] "=m"(got[3])
                 : [m0] "m"(mmx[0]), [m1] "m"(mmx[1]), [m2] "m"(mmx[2]), [m3] "m"(mmx[3]), [bad] "a"(x87_bad)
                 : "ecx", "memory");
    x87_bad = 0;
    RemoveVectoredExceptionHandler(veh);
    if (x87_faults != 1) FAIL("MMX: %ld faults, wanted 1", x87_faults);
    for (i = 0; i < 4; i++)
        if (got[i] != mmx[i]) FAIL("MMX value %d came back as %#llx, wanted %#llx", i, got[i], mmx[i]);
}

/* The same values in code on an RWX page that writes to its own page, which FEX
 * handles by running the block again from the store */
static void x87_inline_smc(void)
{
    static const BYTE code[] =
    {
        0xd9, 0xe8,       /* fld1 */
        0xd8, 0x40, 0x40, /* fadds 0x40(%eax) */
        0xd8, 0x48, 0x40, /* fmuls 0x40(%eax) */
        0x88, 0x40, 0x48, /* mov %al, 0x48(%eax) */
        0xdd, 0x19,       /* fstpl (%ecx) */
        0xc3,             /* ret */
    };
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    ULONG_PTR ax;
    double r, *rp;
    int i;

    memcpy(page, code, sizeof(code));
    memcpy(page + 0x40, &x87_three, sizeof(x87_three));
    set_code(page, PAGE);
    for (i = 0; i < 3; i++)
    {
        r = 0;
        rp = &r;
        ax = (ULONG_PTR)page;
        asm volatile("call *%[fn]\n\tfnstsw %%ax" : "+a"(ax), "+c"(rp) : [fn] "d"(page) : "memory");
        if (r != 12.0 || (ax & 0x3800)) FAIL("call %d: got %g with TOP %d, wanted 12 with TOP 0", i, r, (int)(ax >> 11) & 7);
    }
}

/* The vector cases load all YMM and MMX registers with old values and, in the
 * next block, with new ones. An instruction of that block then faults, so the
 * upper halves of the YMM registers and the MMX registers have not reached
 * FEX's context yet. The registers are stored after it. name##_at stores them
 * instead of that instruction, which is what its handler must see. The code
 * only takes its addresses from registers, so that it also runs from a copy. */
typedef struct
{
    BYTE ymm[16][32];
    ULONGLONG mm[8];
} vector_regs;

#ifdef __x86_64__
#define VECTOR_REG(r) "%r" r
#define VECTOR_YMMS 16
#define VECTOR_LIST "0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15"
#define VECTOR_CLOBBER                                                                                        \
    "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", \
        "xmm13", "xmm14", "xmm15"
#else
#define VECTOR_REG(r) "%e" r
#define VECTOR_YMMS 8
#define VECTOR_LIST "0,1,2,3,4,5,6,7"
#define VECTOR_CLOBBER "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7"
#endif

#define VECTOR_LOAD_YMM(from) ".irp n," VECTOR_LIST "\n\tvmovups 32*\\n(" VECTOR_REG(from) "), %ymm\\n\n\t.endr\n\t"
#define VECTOR_LOAD(from)                                                                        \
    VECTOR_LOAD_YMM(from) ".irp n,0,1,2,3,4,5,6,7\n\tmovq 512+8*\\n(" VECTOR_REG(from) "), %mm\\n\n\t.endr\n\t"
#define VECTOR_STORE(to)                                                                         \
    ".irp n," VECTOR_LIST "\n\tvmovups %ymm\\n, 32*\\n(" VECTOR_REG(to) ")\n\t.endr\n\t"          \
    ".irp n,0,1,2,3,4,5,6,7\n\tmovq %mm\\n, 512+8*\\n(" VECTOR_REG(to) ")\n\t.endr\n\t"
#define VECTOR_FUNCTION(name, first, second)                                                     \
    asm(".text\n" #name ":\n\t" first "call 9f\n\tjmp 8f\n9:\n\tret\n8:\n\t"                      \
        second "\n\t" VECTOR_STORE("dx") "emms\n\tvzeroupper\n\tret\n" #name "_end:\n");         \
    extern const BYTE name[] asm(#name), name##_end[] asm(#name "_end")
/* insn faults, before and after are the instructions around it */
#define VECTOR_CODE(name, before, insn, after)                                                   \
    VECTOR_FUNCTION(name, VECTOR_LOAD("ax"), VECTOR_LOAD("si") before insn "\n\t" after);         \
    VECTOR_FUNCTION(name##_at, VECTOR_LOAD("ax"), VECTOR_LOAD("si") before)

VECTOR_CODE(vector_store, "", "vmovups %ymm0, (" VECTOR_REG("di") ")", "");
VECTOR_CODE(vector_add, "", "lock addl $1, (" VECTOR_REG("di") ")", "");
VECTOR_CODE(vector_load, "", "vmovups (" VECTOR_REG("di") "), %ymm0", "");
VECTOR_CODE(vector_and, "", "vandps (" VECTOR_REG("di") "), %ymm1, %ymm1", "");
VECTOR_CODE(vector_mask_load, "vcmpps $15, %ymm2, %ymm2, %ymm2\n\t",
            "vmaskmovps (" VECTOR_REG("di") "), %ymm2, %ymm3", "");
VECTOR_CODE(vector_mask_load_self, "vcmpps $15, %ymm2, %ymm2, %ymm2\n\t",
            "vmaskmovps (" VECTOR_REG("di") "), %ymm2, %ymm2", "");
VECTOR_CODE(vector_load_near, "", "vmovups -48(" VECTOR_REG("di") "), %ymm0", "");
VECTOR_CODE(vector_load_far, "", "vmovups -512(" VECTOR_REG("di") "), %ymm0", "");
#ifdef __x86_64__
#define VECTOR_TEB "%gs:"
#else
#define VECTOR_TEB "%fs:"
#endif
VECTOR_CODE(vector_load_teb, "", "vmovups " VECTOR_TEB "(" VECTOR_REG("di") "), %ymm0", "");
VECTOR_CODE(vector_load_store, "", "vmovups (" VECTOR_REG("di") "), %ymm5", "vmovups %ymm5, 32(" VECTOR_REG("di") ")");
VECTOR_CODE(vector_mask_store, "vcmpps $15, %ymm2, %ymm2, %ymm2\n\t",
            "vmaskmovps %ymm3, %ymm2, (" VECTOR_REG("di") ")", "");
/* Zero and computed registers, and ones the instructions after the first store overwrite */
VECTOR_CODE(vector_compute,
            "vxorps %ymm1, %ymm1, %ymm1\n\tvandps %ymm3, %ymm2, %ymm2\n\tpaddb %mm1, %mm0\n\tpxor %mm3, %mm3\n\t",
            "vmovups %ymm0, (" VECTOR_REG("di") ")",
            "vorps %ymm5, %ymm4, %ymm4\n\tvmovaps %ymm4, %ymm2\n\tpaddb %mm5, %mm4\n\tmovq %mm4, %mm0\n\t"
            "vmovups %ymm2, 32(" VECTOR_REG("di") ")\n\tvxorps %ymm4, %ymm4, %ymm4\n\tpxor %mm4, %mm4\n\t"
            "movq %mm0, 24(" VECTOR_REG("di") ")");
/* A store, and then MMX registers that lose their values. Nothing reads those of MM1 to MM7 after the store. */
VECTOR_CODE(vector_mmx_store, "", "movq %mm0, (" VECTOR_REG("di") ")",
            ".irp n,0,1,2,3,4,5,6,7\n\tpxor %mm\\n, %mm\\n\n\t.endr");
/* A store of a value that an earlier block left on the x87 stack, which FEX loads and converts for it, and then
 * registers that lose their values */
#define VECTOR_X87_FIRST VECTOR_LOAD_YMM("ax") "emms\n\tfldl 512(" VECTOR_REG("si") ")\n\t"
VECTOR_FUNCTION(vector_x87_store, VECTOR_X87_FIRST,
                VECTOR_LOAD_YMM("si") "fstpl (" VECTOR_REG("di") ")\n\t"
                ".irp n,0,1,2,3,4,5,6,7\n\tvxorps %ymm\\n, %ymm\\n, %ymm\\n\n\t.endr");
VECTOR_FUNCTION(vector_x87_store_at, VECTOR_X87_FIRST, VECTOR_LOAD_YMM("si"));
/* 128 bytes per round */
asm(".text\nvector_copy:\n\t"
    ".irp n,0,1,2,3\n\tvmovups 32*\\n(" VECTOR_REG("si") "), %ymm\\n\n\t.endr\n\t"
    ".irp n,0,1,2,3\n\tvmovups %ymm\\n, 32*\\n(" VECTOR_REG("di") ")\n\t.endr\n\t"
    "add $128, " VECTOR_REG("si") "\n\tadd $128, " VECTOR_REG("di") "\n\tsub $128, " VECTOR_REG("cx") "\n\t"
    "jnz vector_copy\n\tvzeroupper\n\tret\n");
extern const BYTE vector_copy[] asm("vector_copy");

enum vector_action
{
    VECTOR_KEEP,       /* the handler changes nothing in the context */
    VECTOR_CHANGE,     /* it changes YMM3 and MM2 */
    VECTOR_NO_XSTATE,  /* it takes the YMM registers out of the context */
};

static vector_regs vector_old, vector_new, vector_seen; /* what the last context of vector_handler had */
static volatile ULONG_PTR vector_bad;
static volatile SIZE_T vector_size; /* from vector_bad on */
static volatile LONG vector_faults;
static volatile ULONG_PTR vector_addresses[2]; /* that the first faults reported */
static enum vector_action vector_action;

static BOOL has_avx(void)
{
    unsigned int a = 1, b, c = 0, d;

    asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    return (c & 0x18000000) == 0x18000000;
}

/* In front of handler. Makes the page writable and runs the instruction again. */
static LONG CALLBACK vector_handler(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    CONTEXT *context = e->ContextRecord;
    BYTE *high = LocateXStateFeature(context, XSTATE_AVX, NULL);
#ifdef __x86_64__
    BYTE *low = (BYTE *)context->FltSave.XmmRegisters, *mm = (BYTE *)context->FltSave.FloatRegisters;
#else
    BYTE *low = context->ExtendedRegisters + 160, *mm = context->ExtendedRegisters + 32;
#endif
    int i;

    if (r->ExceptionCode != AV || r->NumberParameters < 2 || !vector_bad
        || r->ExceptionInformation[1] - vector_bad >= vector_size)
        return EXCEPTION_CONTINUE_SEARCH;
    if (!high) FAIL("the context has no YMM registers");
    if (vector_faults < 2) vector_addresses[vector_faults] = r->ExceptionInformation[1];
    InterlockedIncrement(&vector_faults);
    protect((void *)(r->ExceptionInformation[1] & ~(ULONG_PTR)(PAGE - 1)), PAGE, PAGE_READWRITE);
    for (i = 0; i < VECTOR_YMMS; i++)
    {
        memcpy(vector_seen.ymm[i], low + 16 * i, 16);
        memcpy(vector_seen.ymm[i] + 16, high + 16 * i, 16);
    }
    for (i = 0; i < 8; i++) memcpy(&vector_seen.mm[i], mm + 16 * i, 8);
    if (vector_action == VECTOR_CHANGE)
    {
        SetXStateFeaturesMask(context, XSTATE_MASK_AVX);
        memset(high + 16 * 3, 0xa3, 16);
        memset(mm + 16 * 2, 0xa2, 8);
#ifndef __x86_64__
        memset(context->FloatSave.RegisterArea + 10 * 2, 0xa2, 8);
#endif
    }
    /* The bit of CONTEXT_XSTATE, which is not defined for i686 */
    if (vector_action == VECTOR_NO_XSTATE) context->ContextFlags &= ~0x40;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void vector_call(const BYTE *code, BYTE *target, vector_regs *got)
{
    ULONG_PTR cx = 0;

    memset(got, 0, sizeof(*got));
    vector_faults = 0;
    asm volatile("call *%[fn]" : "+c"(cx) : [fn] "b"(code), "a"(&vector_old), "S"(&vector_new), "D"(target), "d"(got)
                 : "memory", "cc", VECTOR_CLOBBER);
}

/* where: after the code or in its handler, mmx: whether to compare the MMX registers */
static void vector_check(const char *what, const char *where, const vector_regs *got, const vector_regs *want, BOOL mmx,
                         int want_faults)
{
    int i, high = 0, low = 0, mm = 0;

    for (i = 0; i < VECTOR_YMMS; i++)
    {
        low |= !!memcmp(got->ymm[i], want->ymm[i], 16) << i;
        high |= !!memcmp(got->ymm[i] + 16, want->ymm[i] + 16, 16) << i;
    }
    for (i = 0; mmx && i < 8; i++) mm |= (got->mm[i] != want->mm[i]) << i;
    if (vector_faults != want_faults) FAIL("%s: %ld faults, wanted %d", what, vector_faults, want_faults);
    if (low || high || mm)
        FAIL("%s: wrong registers %s, as masks: XMM %#x, upper halves of YMM %#x, MMX %#x", what, where, low, high, mm);
}

static BOOL vector_init(void)
{
    int i, j;

    if (!has_avx())
    {
        printf("wine-build smoke test: %s %s skipped, no AVX\n", ARCH, current);
        return FALSE;
    }
    for (i = 0; i < 16; i++)
        for (j = 0; j < 32; j++)
        {
            vector_old.ymm[i][j] = 0x80 | (i * 7 + j);
            vector_new.ymm[i][j] = (i * 11 + j) & 0x7f;
        }
    for (i = 0; i < 8; i++)
    {
        vector_old.mm[i] = 0x8182838485868700ull + i;
        vector_new.mm[i] = 0x0102030405060700ull + i;
    }
    return TRUE;
}

/* Copies memory whose pages the handler makes accessible one by one */
static void vector_copy_fault(void)
{
    enum { SIZE = 16 * PAGE };
    BYTE *from = new_pages(SIZE, PAGE_READWRITE), *to = new_pages(SIZE, PAGE_NOACCESS), *di = to, *si = from;
    SIZE_T i, cx = SIZE;
    int wrong = 0;

    for (i = 0; i < SIZE; i++) from[i] = i * 31 + (i >> 8);
    vector_bad = (ULONG_PTR)to;
    vector_size = SIZE;
    vector_action = VECTOR_KEEP;
    vector_faults = 0;
    asm volatile("call *%[fn]" : "+S"(si), "+D"(di), "+c"(cx) : [fn] "a"(vector_copy) : "memory", "cc", VECTOR_CLOBBER);
    if (vector_faults != SIZE / PAGE) FAIL("copy: %ld faults, wanted %d", vector_faults, SIZE / PAGE);
    for (i = 0; i < SIZE; i++) wrong += from[i] != to[i];
    if (wrong) FAIL("copy: %d of %d bytes are wrong", wrong, SIZE);
}

/* Each code runs without a fault first, for the registers and the memory that the run with one must leave. */
static void vector_fault(void)
{
    static const struct
    {
        const char *name;
        const BYTE *code, *at;
        int offset; /* of its operand from the start of the second page */
        enum vector_action action;
        BOOL x87; /* the context has the x87 stack in its MMX registers */
        int displacement; /* of its operand from DI */
        BOOL teb; /* the operand is relative to the TEB */
    } vector_cases[] =
    {
        {"the handler changes no register", vector_store, vector_store_at, 0, VECTOR_KEEP},
        {"the handler changes YMM3 and MM2", vector_store, vector_store_at, 0, VECTOR_CHANGE},
        {"the handler returns no YMM registers", vector_store, vector_store_at, 0, VECTOR_NO_XSTATE},
        {"registers computed before and after the fault", vector_compute, vector_compute_at, 0, VECTOR_KEEP},
        {"MMX store, then overwritten registers", vector_mmx_store, vector_mmx_store_at, 0, VECTOR_KEEP},
        {"x87 store, then overwritten registers", vector_x87_store, vector_x87_store_at, 0, VECTOR_KEEP, TRUE},
        {"store across the page's start", vector_store, vector_store_at, -16, VECTOR_KEEP},
        {"load across the page's start", vector_load, vector_load_at, -16, VECTOR_KEEP},
        {"load that faults on its first byte", vector_load, vector_load_at, 0, VECTOR_KEEP},
        {"load below its register", vector_load_near, vector_load_near_at, -16, VECTOR_KEEP, FALSE, -48},
        {"load far below its register", vector_load_far, vector_load_far_at, -16, VECTOR_KEEP, FALSE, -512},
        {"load relative to the TEB", vector_load_teb, vector_load_teb_at, -16, VECTOR_KEEP, FALSE, 0, TRUE},
        {"operation with an operand across the page's start", vector_and, vector_and_at, -16, VECTOR_KEEP},
        {"load that a store follows", vector_load_store, vector_load_store_at, -16, VECTOR_KEEP},
        {"masked load across the page's start", vector_mask_load, vector_mask_load_at, -16, VECTOR_KEEP},
        {"masked load into its mask", vector_mask_load_self, vector_mask_load_self_at, -16, VECTOR_KEEP},
        {"masked store across the page's start", vector_mask_store, vector_mask_store_at, -16, VECTOR_KEEP},
        {"locked add across the page's start", vector_add, vector_add_at, -2, VECTOR_KEEP},
    };
    static const struct
    {
        const char *name;
        BOOL first, second; /* the pages without access */
    } places[] = {{"second page", FALSE, TRUE}, {"first page", TRUE, FALSE}, {"both pages", TRUE, TRUE}};
    BYTE *page = new_pages(2 * PAGE, PAGE_READWRITE) + PAGE, memory[128];
    vector_regs got, want, want_seen;
    void *veh;
    size_t i, j;
    int k;

    if (!vector_init()) return;
    veh = AddVectoredExceptionHandler(1, vector_handler);
    for (i = 0; i < sizeof(vector_cases) / sizeof(vector_cases[0]); i++)
    {
        BYTE *operand = page + vector_cases[i].offset, *target = operand - vector_cases[i].displacement;
        BOOL mmx = !vector_cases[i].x87;

        if (vector_cases[i].teb) target -= (ULONG_PTR)NtCurrentTeb();
        vector_bad = (ULONG_PTR)page - PAGE;
        vector_size = 2 * PAGE;
        vector_call(vector_cases[i].at, target, &want_seen);
        memset(page - 64, 0x55, sizeof(memory));
        vector_call(vector_cases[i].code, target, &want);
        vector_check(vector_cases[i].name, "without a fault", &want, &want, mmx, 0);
        memcpy(memory, page - 64, sizeof(memory));
        if (vector_cases[i].action == VECTOR_CHANGE)
        {
            memset(want.ymm[3] + 16, 0xa3, 16);
            memset(&want.mm[2], 0xa2, 8);
        }

        for (j = 0; j < (operand < page ? sizeof(places) / sizeof(places[0]) : 1); j++)
        {
            const int want_faults = places[j].first + places[j].second;
            char name[128];

            snprintf(name, sizeof(name), "%s, no access to the %s", vector_cases[i].name, places[j].name);
            memset(page - 64, 0x55, sizeof(memory));
            if (places[j].first) protect(page - PAGE, PAGE, PAGE_NOACCESS);
            if (places[j].second) protect(page, PAGE, PAGE_NOACCESS);
            vector_action = vector_cases[i].action;
            vector_call(vector_cases[i].code, target, &got);
            vector_check(name, "in the handler", &vector_seen, &want_seen, mmx, want_faults);
            vector_check(name, "after the code", &got, &want, mmx, want_faults);
            for (k = 0; k < want_faults; k++)
            {
                BYTE *address = places[j].first && !k ? operand : page;

                if (vector_addresses[k] != (ULONG_PTR)address)
                    FAIL("%s: fault %d is at %p, wanted %p", name, k, (void *)vector_addresses[k], address);
            }
            if (memcmp(page - 64, memory, sizeof(memory))) FAIL("%s: wrong bytes in memory", name);
        }
    }
    vector_copy_fault();
    vector_bad = 0;
    RemoveVectoredExceptionHandler(veh);
}

/* An integer a 64-bit float cannot hold, pushed in the block that faults and popped in the next one. The second time
 * the block first stores a value of the block before it, after which FEX keeps the x87 stack in another way. */
static void x87_fild_fault(void)
{
    static const LONGLONG integer = (1ll << 53) + 1;
    static const double before = 1.5;
    LONG *page = (LONG *)new_pages(PAGE, PAGE_NOACCESS);
    LONGLONG got[2] = {0};
    double stored = 0;
    void *veh = AddVectoredExceptionHandler(1, vector_handler);
    int i;

    vector_bad = (ULONG_PTR)page;
    vector_size = PAGE;
    vector_action = VECTOR_KEEP;
    vector_faults = 0;
    asm volatile("fildll %[in]\n\tmovl $1, (%[page])\n\tjmp 1f\n1:\n\tfistpll %[out]"
                 : [out] "=m"(got[0]) : [in] "m"(integer), [page] "r"(page) : "memory", "st");
    protect(page, PAGE, PAGE_NOACCESS);
    asm volatile("fldl %[before]\n\tjmp 1f\n1:\n\tfstpl %[stored]\n\tfildll %[in]\n\tmovl $1, (%[page])\n\tjmp 2f\n2:\n\t"
                 "fistpll %[out]"
                 : [out] "=m"(got[1]), [stored] "=m"(stored)
                 : [before] "m"(before), [in] "m"(integer), [page] "r"(page) : "memory", "st");
    vector_bad = 0;
    RemoveVectoredExceptionHandler(veh);
    if (vector_faults != 2) FAIL("%ld faults, wanted 2", vector_faults);
    if (stored != before) FAIL("FSTP stored %f, not %f", stored, before);
    for (i = 0; i < 2; i++)
        if (got[i] != integer) FAIL("FISTP %d stored %I64d, not %I64d", i, got[i], integer);
}

/* The same registers around stores that fault in FEX without the program seeing it */
static void vector_own_faults(void)
{
    BYTE *page = new_pages(2 * PAGE, PAGE_EXECUTE_READWRITE);
    vector_regs got;
    int i;

    if (!vector_init()) return;
    vector_call(vector_store, trapped_page() + PAGE / 2, &got);
    vector_check("store into a page with compiled code", "after the code", &got, &vector_new, TRUE, 0);
    vector_call(vector_add, new_pages(PAGE, PAGE_READWRITE) + 62, &got);
    vector_check("locked add over two cache lines", "after the code", &got, &vector_new, TRUE, 0);
    memcpy(page, vector_store, vector_store_end - vector_store);
    set_code(page, 2 * PAGE);
    for (i = 0; i < 3; i++)
    {
        vector_call(page, page + PAGE - 64, &got);
        vector_check("store into the page of the code", "after the code", &got, &vector_new, TRUE, 0);
    }
}

/* A push into the code's own page after a load and a store that pops it: the
 * x87 state at the push is the one the block started with, which FEX must keep
 * when it runs the block again from the push. */
static void x87_push_smc(void)
{
    static const BYTE code[] =
    {
        0xd9, 0x40, 0x40,             /* flds 0x40(%eax) */
        0xd9, 0x19,                   /* fstps (%ecx) */
#ifdef __x86_64__
        0x48, 0x89, 0xe2,             /* mov %rsp, %rdx */
        0x48, 0x8d, 0x60, 0x7c,       /* lea 0x7c(%rax), %rsp */
        0x51,                         /* push %rcx */
        0x48, 0x89, 0xd4,             /* mov %rdx, %rsp */
#else
        0x89, 0xe2,                   /* mov %esp, %edx */
        0x8d, 0x60, 0x7c,             /* lea 0x7c(%eax), %esp */
        0x51,                         /* push %ecx */
        0x89, 0xd4,                   /* mov %edx, %esp */
#endif
        0xc3,                         /* ret */
    };
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE area[512 + 16];
    BYTE *fx = (BYTE *)(((ULONG_PTR)area + 15) & ~(ULONG_PTR)15);
    ULONG_PTR ax, dx;
    float f, *fp;
    int i;

    memcpy(page, code, sizeof(code));
    memcpy(page + 0x40, &x87_three, sizeof(x87_three));
    set_code(page, PAGE);
    for (i = 0; i < 3; i++)
    {
        f = 0;
        fp = &f;
        ax = (ULONG_PTR)page;
        asm volatile("call *%[fn]\n\tfnstsw %%ax" : "+a"(ax), "+c"(fp), "=d"(dx) : [fn] "r"(page) : "memory");
        asm volatile("fxsave %0" : "=m"(*(BYTE (*)[512])fx));
        if (f != 3.0f || (ax & 0x3800) || fx[4])
            FAIL("call %d: stored %g with TOP %d and tags %#x, wanted 3 with TOP 0 and no tags", i, f, (int)(ax >> 11) & 7, fx[4]);
    }
}

#ifdef __x86_64__
#define INC_ECX 0xff, 0xc1 /* inc %ecx */
#define INC_EAX 0xff, 0xc0 /* inc %eax */
#define REX_W 0x48,
#define ADDR_BYTES 8
#else
#define INC_ECX 0x41 /* inc %ecx */
#define INC_EAX 0x40 /* inc %eax */
#define REX_W
#define ADDR_BYTES 4
#endif

/* Stores into the code's own page, each after an inc that has no memory
 * operand: a mov to a memory offset, a pushf and a maskmovdqu, whose address is
 * implicit. FEX resumes the block at the store, which must run the inc once:
 * at the last instruction before the store that FEX keeps a RIP entry for, it
 * ran the inc again. */
static void inline_smc_rerun(void)
{
    /* At 0x000: inc %eax; mov %eax, <page + 0x800>; ret */
    static const BYTE moffs[] = {INC_EAX, 0xa3};
    /* At 0x100, with the page's 0xe00 in eax: the pushf writes below 0xe7c */
    static const BYTE pushf[] =
    {
        REX_W 0x89, 0xe2,       /* mov %esp, %edx */
        REX_W 0x8d, 0x60, 0x7c, /* lea 0x7c(%eax), %esp */
        INC_ECX,
        0x9c,                   /* pushf */
        REX_W 0x89, 0xd4,       /* mov %edx, %esp */
        0xc3,                   /* ret */
    };
    /* At 0x200, with the page's 0xf00 in edi: stores ecx before the inc */
    static const BYTE maskmov[] =
    {
        0x66, 0x0f, 0x76, 0xc0, /* pcmpeqd %xmm0, %xmm0 */
        0x66, 0x0f, 0x6e, 0xc9, /* movd %ecx, %xmm1 */
        INC_ECX,
        0x66, 0x0f, 0xf7, 0xc8, /* maskmovdqu %xmm0, %xmm1 */
        0xc3,                   /* ret */
    };
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    ULONG_PTR addr = (ULONG_PTR)page + 0x800, ax, cx, dx;
    DWORD stored;
    int i;

    memcpy(page, moffs, sizeof(moffs));
    memcpy(page + sizeof(moffs), &addr, ADDR_BYTES);
    page[sizeof(moffs) + ADDR_BYTES] = 0xc3;
    memcpy(page + 0x100, pushf, sizeof(pushf));
    memcpy(page + 0x200, maskmov, sizeof(maskmov));
    set_code(page, PAGE);
    for (i = 0; i < 3; i++)
    {
        ax = 100 * i;
        asm volatile("call *%[fn]" : "+a"(ax) : [fn] "r"(page) : "memory", "cc");
        memcpy(&stored, page + 0x800, sizeof(stored));
        if (ax != 100 * i + 1 || stored != 100 * i + 1)
            FAIL("mov to a memory offset, call %d: eax %lu, stored %lu, wanted %d", i, (unsigned long)ax,
                 (unsigned long)stored, 100 * i + 1);

        ax = (ULONG_PTR)page + 0xe00;
        cx = 100 * i;
        asm volatile("call *%[fn]" : "+a"(ax), "+c"(cx), "=d"(dx) : [fn] "r"(page + 0x100) : "memory", "cc");
        if (cx != 100 * i + 1) FAIL("pushf, call %d: ecx %lu, wanted %d", i, (unsigned long)cx, 100 * i + 1);

        cx = 100 * i;
        asm volatile("call *%[fn]" : "+c"(cx) : [fn] "r"(page + 0x200), "D"(page + 0xf00) : "memory", "cc", "xmm0", "xmm1");
        memcpy(&stored, page + 0xf00, sizeof(stored));
        if (cx != 100 * i + 1 || stored != 100 * i)
            FAIL("maskmovdqu, call %d: ecx %lu, stored %lu, wanted %d and %d", i, (unsigned long)cx,
                 (unsigned long)stored, 100 * i + 1, 100 * i);
    }
}

/* mov <counter>, %eax; inc %eax; mov %eax, <counter>; ret */
static void put_counter(BYTE *p, const void *counter)
{
    static const BYTE load[] = {0xa1}, store[] = {INC_EAX, 0xa3};

    memcpy(p, load, sizeof(load));
    memcpy(p += sizeof(load), &counter, ADDR_BYTES);
    memcpy(p += ADDR_BYTES, store, sizeof(store));
    memcpy(p += sizeof(store), &counter, ADDR_BYTES);
    p[ADDR_BYTES] = 0xc3;
}

/* A counter on a writable code page that the code there increments on every
 * call, as the hooks of a patch DLL do with their variables, then writes to the
 * code of that page: a store into the immediate of the next instruction and
 * writes from outside into a function there. Once the stores keep faulting, FEX
 * leaves the page writable and the code compiled from it checks each
 * instruction before it runs it, which must still see every write to the
 * code, and run each store once. */
static void validated_page(void)
{
    /* At 0x000: the counter of put_counter, at 0x800.
     * At 0x100: mov %eax, <the immediate of the next mov>; mov $0, %eax; ret.
     * At 0x200: mov $value, %eax; ret, which this function writes. */
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    ULONG_PTR imm = (ULONG_PTR)page + 0x100 + 1 + ADDR_BYTES + 1, ax;
    DWORD stored;
    unsigned int i;

    put_counter(page, page + 0x800);
    page[0x100] = 0xa3;
    memcpy(page + 0x101, &imm, ADDR_BYTES);
    put_code(page + 0x100 + 1 + ADDR_BYTES, 0);
    put_code(page + 0x200, 0);
    set_code(page, PAGE);
    for (i = 1; i <= 1000; i++)
    {
        asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(page) : "memory", "cc");
        memcpy(&stored, page + 0x800, sizeof(stored));
        if (ax != i || stored != i) FAIL("counter, call %u: eax %lu, stored %lu", i, (unsigned long)ax, (unsigned long)stored);
    }
    for (i = 1; i <= 100; i++)
    {
        ax = i;
        asm volatile("call *%[fn]" : "+a"(ax) : [fn] "r"(page + 0x100) : "memory", "cc");
        if (ax != i) FAIL("store into the next instruction, call %u: eax %lu", i, (unsigned long)ax);
        put_code(page + 0x200, i);
        asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(page + 0x200) : "memory", "cc");
        if (ax != i) FAIL("write from outside, call %u: eax %lu", i, (unsigned long)ax);
    }
}

/* A function on the only writable page of a range of code, as a hook leaves
 * the page of a function it patches in place, that the program writes before
 * each call until FEX leaves the page writable. Each call goes through code
 * above it that has not run before, so FEX compiles that code right before it
 * compiles the function again. The function must still return what was
 * written: the range FEX looked up for the code above must not cover the
 * writable page, or the function's code would not check its instructions.
 * The rounds are several times the write faults FEX needs within a second to
 * leave a page writable. */
static void validated_page_below(void)
{
    BYTE *base = new_pages((1 + VALIDATED_BELOW_PAGES) * PAGE, PAGE_READWRITE), *fn = base + 0x100, *t;
    unsigned int i, rounds = VALIDATED_BELOW_PAGES * PAGE / VALIDATED_BELOW_STRIDE;
    ULONG_PTR ax;
    LONG rel;

    put_code(fn, 0);
    /* At each stride of the pages above: call fn; ret */
    memset(base + PAGE, 0xcc, VALIDATED_BELOW_PAGES * PAGE);
    for (i = 0; i < rounds; i++)
    {
        t = base + PAGE + i * VALIDATED_BELOW_STRIDE;
        rel = fn - (t + 5);
        t[0] = 0xe8;
        memcpy(t + 1, &rel, 4);
        t[5] = 0xc3;
    }
    set_code(base, (1 + VALIDATED_BELOW_PAGES) * PAGE);
    protect(base, (1 + VALIDATED_BELOW_PAGES) * PAGE, PAGE_EXECUTE_READ);
    protect(base, PAGE, PAGE_EXECUTE_READWRITE);
    for (i = 1; i <= rounds; i++)
    {
        memcpy(fn + 1, &i, 4);
        t = base + PAGE + (i - 1) * VALIDATED_BELOW_STRIDE;
        asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(t) : "memory", "cc");
        if (ax != i) FAIL("call %u: eax %lu", i, (unsigned long)ax);
    }
}

static DWORD run_code(const BYTE *fn)
{
    ULONG_PTR ax;

    asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(fn) : "ecx", "memory", "cc");
    return ax;
}

/* e8 for a call, e9 for a jump */
static void put_branch(BYTE *p, BYTE op, const BYTE *target)
{
    LONG rel = target - (p + 5);

    p[0] = op;
    memcpy(p + 1, &rel, 4);
}

/* KEPT_INSTS times add $1, %ecx; then mov value, %eax; ret. Returns the mov. */
static BYTE *put_long_code(BYTE *p, int value)
{
    unsigned int i;

    for (i = 0; i < KEPT_INSTS; i++, p += 3) memcpy(p, "\x83\xc1\x01", 3);
    put_code(p, value);
    return p;
}

/* Code whose pages are protected and written again and again, as mods do that
 * patch a game every frame, mostly with the bytes that are there. FEX keeps
 * the blocks such a write drops and takes them back when their code is as it
 * was. Every call must return what was written last, through a call from
 * another page and in a block with a part on a second page as well, for bytes
 * that stay, that take turns, that differ in one byte or that are new, and in
 * memory that was freed and allocated again at the address. */
static void kept_code(void)
{
    static const int values[] = {1, 1, 1, 2, 1, 2, 2, 0x1000001, 1, 3, 4, 5, 6, 1};
    BYTE *base = new_pages(3 * PAGE, PAGE_READWRITE), *fn = base + 0x100, *caller = base + 2 * PAGE + 0x100;
    BYTE *jump = base + PAGE - 0x10, *second = base + PAGE + 0x200;
    int value = 0, second_value = 0;
    unsigned int i;

    put_code(fn, value);
    put_branch(jump, 0xe9, second);
    put_code(second, second_value);
    put_branch(caller, 0xe8, fn);
    caller[5] = 0xc3;
    set_code(base, 3 * PAGE);
    protect(base, 3 * PAGE, PAGE_EXECUTE_READ);
    for (i = 0; i < KEPT_ROUNDS; i++)
    {
        int next = i % 16 == 15 ? 1000 + i : values[i % (sizeof(values) / sizeof(values[0]))];
        BYTE *page = i % 3 == 2 ? base + PAGE : base;

        protect(page, PAGE, i % 4 == 1 ? PAGE_READWRITE : PAGE_EXECUTE_READWRITE);
        /* Every fifth round is a protect without a write */
        if (i % 5 != 4)
        {
            if (page == base) memcpy(fn + 1, &next, 4), value = next;
            else memcpy(second + 1, &next, 4), second_value = next;
        }
        if (i % 4 == 2) set_code(page, PAGE);
        else protect(page, PAGE, PAGE_EXECUTE_READ);
        if (run_code(fn) != value) FAIL("round %u: %#lx, wrote %#x", i, run_code(fn), value);
        if (run_code(caller) != value) FAIL("round %u, called: %#lx, wrote %#x", i, run_code(caller), value);
        if (run_code(jump) != second_value) FAIL("round %u, second page: %#lx, wrote %#x", i, run_code(jump), second_value);
    }
    for (i = 0; i < 50; i++)
    {
        if (!VirtualFree(base, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
        if (VirtualAlloc(base, 3 * PAGE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != base) FAIL("VirtualAlloc: %lu", GetLastError());
        put_code(fn, values[i % 6]);
        set_code(base, 3 * PAGE);
        protect(base, 3 * PAGE, PAGE_EXECUTE_READ);
        if (run_code(fn) != values[i % 6]) FAIL("allocation %u: %#lx, wrote %#x", i, run_code(fn), values[i % 6]);
    }
}

/* Makes the page writable and read-only again until FEX has taken the code on
 * it back */
static void keep_code(BYTE *page, const BYTE *fn, int value)
{
    int i;

    for (i = 0; i < 4; i++)
    {
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        protect(page, PAGE, PAGE_EXECUTE_READ);
        if (run_code(fn) != value) FAIL("%#lx, wrote %#x", run_code(fn), value);
    }
}

enum take { TAKE_GUARD, TAKE_GUARD_RWX, TAKE_EXECUTE, TAKE_ACCESS, TAKE_DECOMMIT, TAKE_DECOMMIT_GUARD, TAKE_FREE };

/* Code that FEX keeps, on a page that is then taken away and given back with the
 * same bytes: the first page of the block or the second. While the page is gone
 * a call must fault there, and a guard must be hit by the first fetch, once each
 * time it is armed. Each way is a case of its own, so that a failure of one
 * doesn't hide the others. */
static void take_code(enum take way)
{
    BYTE *base = new_pages(2 * PAGE, PAGE_READWRITE), *fn = base + 0x100, *second = base + PAGE + 0x200;
    BOOL guard = way == TAKE_GUARD || way == TAKE_GUARD_RWX || way == TAKE_DECOMMIT_GUARD;
    BYTE copy[2 * PAGE], *page, *target;
    LONG want_faults = 0;
    DWORD r;
    int i;

    put_branch(fn, 0xe9, second);
    put_code(second, 30);
    set_code(base, 2 * PAGE);
    protect(base, 2 * PAGE, PAGE_EXECUTE_READ);
    memcpy(copy, base, 2 * PAGE);
    for (i = 1; i <= KEPT_TAKEN_ROUNDS; i++)
    {
        page = i % 2 ? base + PAGE : base;
        target = i % 2 ? second : fn;
        keep_code(page, fn, 30);
        if (way == TAKE_GUARD) protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
        else if (way == TAKE_GUARD_RWX) protect(page, PAGE, PAGE_EXECUTE_READWRITE | PAGE_GUARD);
        else if (way == TAKE_EXECUTE) protect(page, PAGE, PAGE_READWRITE);
        else if (way == TAKE_ACCESS) protect(page, PAGE, PAGE_NOACCESS);
        else if (way != TAKE_FREE)
        {
            if (!VirtualFree(page, PAGE, MEM_DECOMMIT)) FAIL("VirtualFree: %lu", GetLastError());
        }
        else
        {
            if (!VirtualFree(base, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
            if (VirtualAlloc(base, 2 * PAGE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != base) FAIL("VirtualAlloc: %lu", GetLastError());
            memcpy(base, copy, 2 * PAGE);
            protect(i % 2 ? base : base + PAGE, PAGE, PAGE_EXECUTE_READ);
        }
        if (way != TAKE_GUARD && way != TAKE_GUARD_RWX)
        {
            run_code(fn);
            if (faults != ++want_faults || fault_code != AV || fault_pc != (ULONG_PTR)target)
                FAIL("round %d, gone: %ld faults, wanted %ld, code %#lx pc %p, wanted %p", i, faults, want_faults, fault_code,
                     (void *)fault_pc, target);
            if (way == TAKE_DECOMMIT || way == TAKE_DECOMMIT_GUARD)
            {
                if (!VirtualAlloc(page, PAGE, MEM_COMMIT, PAGE_READWRITE)) FAIL("VirtualAlloc: %lu", GetLastError());
                memcpy(page, copy + (page - base), PAGE);
            }
            protect(page, PAGE, guard ? PAGE_EXECUTE_READ | PAGE_GUARD : PAGE_EXECUTE_READ);
        }
        r = run_code(fn);
        if (r != 30 || faults != want_faults) FAIL("round %d, given back: returned %#lx, %ld faults, wanted %ld", i, r, faults, want_faults);
        if (guards != (guard ? i : 0) || (guard && (guard_info0 != FETCH || guard_info1 != (ULONG_PTR)target)))
            FAIL("round %d: %ld guard exceptions, wanted %d, [1]=%p, wanted %p", i, guards, guard ? i : 0, (void *)guard_info1, target);
        if (run_code(fn) != 30 || guards != (guard ? i : 0)) FAIL("round %d, second call: %ld guard exceptions", i, guards);
    }
}

static void kept_guard(void) { take_code(TAKE_GUARD); }
static void kept_guard_rwx(void) { take_code(TAKE_GUARD_RWX); }
static void kept_noexec(void) { take_code(TAKE_EXECUTE); }
static void kept_noaccess(void) { take_code(TAKE_ACCESS); }
static void kept_decommit(void) { take_code(TAKE_DECOMMIT); }
static void kept_decommit_guard(void) { take_code(TAKE_DECOMMIT_GUARD); }
static void kept_free(void) { take_code(TAKE_FREE); }

/* Code that FEX keeps in a view of a section, which is then unmapped, and a new
 * section mapped at its address, with the same bytes or with others. Only one
 * view of each section exists and its handle is closed, so that FEX traps the
 * writes to it and doesn't check its code. */
static void kept_view(void)
{
    BYTE *view = NULL, *fn;
    HANDLE section;
    int i, value;

    for (i = 1; i <= KEPT_TAKEN_ROUNDS; i++)
    {
        /* The value of the round before in every other round */
        value = 40 + i / 2;
        if (!(section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, VIEW_SIZE, NULL)))
            FAIL("CreateFileMapping: %lu", GetLastError());
        fn = MapViewOfFileEx(section, FILE_MAP_READ | FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, 0, 0, view);
        if (!fn || (view && fn != view)) FAIL("round %d: MapViewOfFileEx at %p: %p, error %lu", i, view, fn, GetLastError());
        view = fn;
        CloseHandle(section);
        put_code(view + 0x100, value);
        if (i == 1) set_code(view, VIEW_SIZE);
        protect(view, PAGE, PAGE_EXECUTE_READ);
        if (run_code(view + 0x100) != value) FAIL("round %d: %#lx, wrote %#x", i, run_code(view + 0x100), value);
        keep_code(view, view + 0x100, value);
        if (!UnmapViewOfFile(view)) FAIL("UnmapViewOfFile: %lu", GetLastError());
        run_code(view + 0x100);
        if (faults != i || fault_code != AV || fault_pc != (ULONG_PTR)view + 0x100)
            FAIL("round %d, unmapped: %ld faults, code %#lx pc %p, wanted %p", i, faults, fault_code, (void *)fault_pc, view + 0x100);
    }
}

static volatile LONG taken_stop, taken_calls;

static DWORD WINAPI taken_runner(void *arg)
{
    while (!taken_stop)
    {
        run_code(arg);
        InterlockedIncrement(&taken_calls);
    }
    return 0;
}

/* The call that ends third from now began after this was called */
static void wait_for_calls(void)
{
    LONG calls = taken_calls;

    while (taken_calls - calls < 3) SwitchToThread();
}

/* The same while another thread runs the code: once the page is gone or the
 * guard is armed, no later call of that thread may run code FEX kept. */
static void take_code_race(enum take way)
{
    BYTE *page = new_pages(PAGE, PAGE_READWRITE), *fn = page + 0x100;
    LONG before;
    HANDLE thread;
    int i;

    put_code(fn, 31);
    set_code(page, PAGE);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    taken_stop = 0;
    if (!(thread = CreateThread(NULL, 0, taken_runner, fn, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    for (i = 1; i <= KEPT_TAKE_RACE_ROUNDS; i++)
    {
        /* Protects only, so FEX takes the code back while the thread runs it */
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        protect(page, PAGE, PAGE_EXECUTE_READ);
        if (i % 4 == 0) wait_for_calls();
        protect(page, PAGE, PAGE_EXECUTE_READWRITE);
        protect(page, PAGE, PAGE_EXECUTE_READ);
        if (way == TAKE_GUARD)
        {
            protect(page, PAGE, PAGE_EXECUTE_READ | PAGE_GUARD);
            wait_for_calls();
            if (guards != i) FAIL("round %d: %ld guard exceptions", i, guards);
            continue;
        }
        protect(page, PAGE, way == TAKE_ACCESS ? PAGE_NOACCESS : PAGE_READWRITE);
        wait_for_calls();
        before = faults;
        wait_for_calls();
        if (faults == before) FAIL("round %d: the code still runs", i);
        protect(page, PAGE, PAGE_EXECUTE_READ);
        wait_for_calls();
        before = faults;
        wait_for_calls();
        if (faults != before) FAIL("round %d: the code faults with its access back", i);
    }
    taken_stop = 1;
    if (WaitForSingleObject(thread, 10000)) FAIL("the thread hangs");
    CloseHandle(thread);
}

static void kept_guard_race(void) { take_code_race(TAKE_GUARD); }
static void kept_noexec_race(void) { take_code_race(TAKE_EXECUTE); }
static void kept_noaccess_race(void) { take_code_race(TAKE_ACCESS); }

static struct
{
    BYTE *fn, *caller;
    int values[KEPT_WRITES + 1];
    /* The writes that have started and those that are done */
    volatile LONG started, done, stop, calls[KEPT_THREADS], bad;
} kept;

static DWORD WINAPI kept_runner(void *arg)
{
    LONG thread = (LONG_PTR)arg, first, last;
    int got;

    while (!kept.stop)
    {
        first = kept.done;
        MemoryBarrier();
        got = run_code(thread % 2 ? kept.caller : kept.fn);
        MemoryBarrier();
        for (last = kept.started; first <= last && kept.values[first] != got; first++);
        if (first > last) InterlockedCompareExchange(&kept.bad, got ? got : -1, 0);
        InterlockedIncrement(&kept.calls[thread]);
    }
    return 0;
}

/* The same with threads that run the code while it is written. A call returns
 * a value that was there while it ran, so one that starts after a write never
 * returns what that write replaced. The values take turns, so FEX takes blocks
 * back while the threads run them, and the writer waits for calls between two
 * writes now and then, which must all return the last value. */
static void kept_code_threads(void)
{
    BYTE *base = new_pages(2 * PAGE, PAGE_READWRITE);
    HANDLE threads[KEPT_THREADS];
    LONG seen[KEPT_THREADS];
    LONG_PTR i, j;

    /* The immediate is aligned, so a call finds the old or the new one */
    kept.fn = base + 0x103;
    kept.caller = base + PAGE + 0x100;
    for (i = 1; i <= KEPT_WRITES; i++) kept.values[i] = i % 32 == 31 ? 1000 + i : 1 + i / 2 % 3;
    kept.values[0] = 1;
    put_code(kept.fn, 1);
    put_branch(kept.caller, 0xe8, kept.fn);
    kept.caller[5] = 0xc3;
    set_code(base, 2 * PAGE);
    protect(base, 2 * PAGE, PAGE_EXECUTE_READ);
    for (i = 0; i < KEPT_THREADS; i++)
        if (!(threads[i] = CreateThread(NULL, 0, kept_runner, (void *)i, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    for (i = 1; i <= KEPT_WRITES && !kept.bad; i++)
    {
        protect(base, PAGE, PAGE_EXECUTE_READWRITE);
        kept.started = i;
        MemoryBarrier();
        *(volatile int *)(kept.fn + 1) = kept.values[i];
        MemoryBarrier();
        /* Every other write is done once its page is read-only again */
        if (i % 2) kept.done = i;
        protect(base, PAGE, PAGE_EXECUTE_READ);
        kept.done = i;
        if (run_code(kept.fn) != kept.values[i]) FAIL("write %ld: %#lx, wrote %#x", (long)i, run_code(kept.fn), kept.values[i]);
        if (i % 16) continue;
        for (j = 0; j < KEPT_THREADS; j++) seen[j] = kept.calls[j];
        for (j = 0; j < KEPT_THREADS; j++)
            while (kept.calls[j] - seen[j] < 3 && !kept.bad) SwitchToThread();
    }
    kept.stop = 1;
    if (WaitForMultipleObjects(KEPT_THREADS, threads, TRUE, 10000)) FAIL("the threads hang");
    for (i = 0; i < KEPT_THREADS; i++) CloseHandle(threads[i]);
    if (kept.bad) FAIL("a thread got %#lx, which was not there during its call", kept.bad);
}

/* Calls function i of many_functions, which returns its number and the round that
 * wrote it last */
static void many_call(BYTE *base, unsigned int i, const int *written)
{
    int want = written[i * MANY_STRIDE / PAGE] * MANY_FUNCS + i;

    if (run_code(base + i * MANY_STRIDE) != want)
        FAIL("function %u: %#lx, wrote %#x", i, run_code(base + i * MANY_STRIDE), want);
}

/* Calls more functions through a register than the lookup cache of a thread has
 * entries, whatever entry FEX picks for an address, so that it grows, and writes
 * over a quarter of them now and then. FEX has to find the entries of these to
 * drop them, also after the cache grew. They are called before any other, and not
 * in the order of their addresses: a call that misses the cache pushes an entry
 * out, and in that order always the one that is called next among those that
 * share a place, so an entry that was left would never be used. */
static void many_functions(void)
{
    BYTE *base = new_pages(MANY_PAGES * PAGE, PAGE_READWRITE);
    int written[MANY_PAGES] = {0}, round;
    unsigned int i, j, page;
    LARGE_INTEGER start;

    for (i = 0; i < MANY_FUNCS; i++) put_code(base + i * MANY_STRIDE, i);
    set_code(base, MANY_PAGES * PAGE);
    protect(base, MANY_PAGES * PAGE, PAGE_EXECUTE_READ);
    for (round = 1; round <= MANY_ROUNDS; round++)
    {
        QueryPerformanceCounter(&start);
        do
            for (i = 0; i < MANY_FUNCS; i++) many_call(base, i, written);
        while (seconds_since(start) < MANY_SECONDS);
        for (page = round % 4; page < MANY_PAGES; page += 4)
        {
            protect(base + page * PAGE, PAGE, PAGE_READWRITE);
            written[page] = round;
            for (i = page * PAGE / MANY_STRIDE; i < (page + 1) * PAGE / MANY_STRIDE; i++)
                put_code(base + i * MANY_STRIDE, round * MANY_FUNCS + i);
            protect(base + page * PAGE, PAGE, PAGE_EXECUTE_READ);
        }
        for (i = 0; i < MANY_FUNCS / 4; i++)
        {
            /* Every one once, as MANY_STEP has no divisor in common with their number */
            j = i * MANY_STEP % (MANY_FUNCS / 4);
            page = j / (PAGE / MANY_STRIDE) * 4 + round % 4;
            many_call(base, page * (PAGE / MANY_STRIDE) + j % (PAGE / MANY_STRIDE), written);
        }
    }
}

static DWORD WINAPI null_caller(void *arg)
{
    BYTE *page = arg;
    int i;

    for (i = 0; i < NULL_CALL_ROUNDS; i++)
    {
        /* The first call finds the lookup cache as the thread got it */
        if (i)
        {
            put_code(page, i);
            put_code(page + 16, 1000 + i);
            protect(page, PAGE, PAGE_EXECUTE_READ);
            set_code(page, PAGE);
            if (run_code(page) != i) FAIL("round %d: the function returned %#lx", i, run_code(page));
            protect(page, PAGE, PAGE_READWRITE);
        }
        faults = 0;
        set_code(NULL, 1);
        run_code(NULL);
        check_fault(AV, NULL, FETCH, NULL);
        if (!i) continue;
        faults = 0;
        protect(page, PAGE, PAGE_EXECUTE_READ);
        set_code(page, PAGE);
        if (run_code(page + 16) != 1000 + i) FAIL("round %d: the function above returned %#lx", i, run_code(page + 16));
        protect(page, PAGE, PAGE_READWRITE);
    }
    return 0;
}

/* Calls NULL, which must fault, as the first thing in a new thread and after a
 * function was dropped that has the same place in FEX's lookup cache as address
 * 0, at any size of the cache, as the low 23 bits of its address are clear. An
 * entry without a block must not look like one of address 0. The function 16
 * bytes above must return its own value. */
static void null_call(void)
{
    BYTE *base = VirtualAlloc(NULL, 2 * NULL_CALL_ALIGN, MEM_RESERVE, PAGE_READWRITE), *page;
    HANDLE thread;
    int i;

    if (!base) FAIL("VirtualAlloc: %lu", GetLastError());
    page = (BYTE *)(((ULONG_PTR)base + NULL_CALL_ALIGN - 1) & -(ULONG_PTR)NULL_CALL_ALIGN);
    if (!VirtualAlloc(page, PAGE, MEM_COMMIT, PAGE_READWRITE)) FAIL("VirtualAlloc: %lu", GetLastError());
    for (i = 0; i < NULL_CALL_THREADS; i++)
    {
        if (!(thread = CreateThread(NULL, 0, null_caller, page, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
        if (WaitForSingleObject(thread, 10000)) FAIL("thread %d hangs", i);
        CloseHandle(thread);
    }
}

static volatile LONG link_round, link_done;

static DWORD WINAPI link_runner(void *arg)
{
    LONG round;

    for (round = 1; round <= LINK_ROUNDS; round++)
    {
        while (link_round < round) YieldProcessor();
        run_code(arg);
        link_done = round;
    }
    return 0;
}

/* A write to a function while another thread's first call of it, from another
 * page, compiles it. FEX links the call to the function once the compile is
 * done. When the write gets in between, that link must not lead to the code
 * from before it, or later calls miss the write. The write is placed all over
 * the time a compile takes, and waits for the compile to end, so it often gets
 * in right after it. */
static void link_race(void)
{
    BYTE *fn = new_pages(4 * PAGE, PAGE_EXECUTE_READWRITE), *caller = new_pages(PAGE, PAGE_EXECUTE_READWRITE), *last;
    LARGE_INTEGER start;
    double compile;
    HANDLE thread;
    int round;

    last = put_long_code(fn, 0);
    put_branch(caller, 0xe8, fn);
    caller[5] = 0xc3;
    set_code(fn, 4 * PAGE);
    set_code(caller, PAGE);
    QueryPerformanceCounter(&start);
    run_code(caller);
    compile = seconds_since(start);
    protect(fn, 4 * PAGE, PAGE_EXECUTE_READWRITE);
    if (!(thread = CreateThread(NULL, 0, link_runner, caller, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    for (round = 1; round <= LINK_ROUNDS; round++)
    {
        QueryPerformanceCounter(&start);
        link_round = round;
        while (seconds_since(start) < compile * (round % 16) / 16);
        protect(last, 6, PAGE_EXECUTE_READWRITE);
        memcpy(last + 1, &round, 4);
        while (link_done < round) YieldProcessor();
        if (run_code(caller) != round) FAIL("round %d: the call returned %ld", round, run_code(caller));
        /* So that the next call compiles the function again */
        protect(last, 6, PAGE_EXECUTE_READWRITE);
        memset(last + 1, 0xff, 4);
    }
    if (WaitForSingleObject(thread, 10000)) FAIL("the thread hangs");
    CloseHandle(thread);
}

static struct
{
    volatile LONG go, waiting;
} held;

/* mov &held, %eax; movl $1, 4(%eax); cmpl $0, (%eax); je to the cmpl; then a
 * cpuid, which serializes, so that the thread must see what was written before
 * held.go, with ebx and edx saved; ret */
static void put_wait(BYTE *p)
{
    static const BYTE rest[] = {0xc7, 0x40, 0x04, 1, 0, 0, 0, 0x83, 0x38, 0x00, 0x74, 0xfb,
                                0x53, 0x52, 0x31, 0xc0, 0x0f, 0xa2, 0x5a, 0x5b, 0xc3};
    void *addr = &held;

#ifdef __x86_64__
    *p++ = 0x48;
#endif
    *p++ = 0xb8;
    memcpy(p, &addr, sizeof(addr));
    memcpy(p + sizeof(addr), rest, sizeof(rest));
}

struct return_run
{
    BYTE *outer, *middle;
    DWORD value;
};

static DWORD WINAPI return_runner(void *arg)
{
    struct return_run *run = arg;

    if (run->middle)
    {
        run_code(run->middle);
        /* In this order, so that the other thread sees no wait before outer's */
        held.waiting = 0;
        held.go = 0;
    }
    run->value = run_code(run->outer);
    return 0;
}

/* The seconds of a call, by the fastest of 20 times 100 of them */
static double call_time(const BYTE *fn)
{
    double best = 1e9, time;
    LARGE_INTEGER start;
    int i, j;

    for (i = 0; i < 20; i++)
    {
        QueryPerformanceCounter(&start);
        for (j = 0; j < 100; j++) run_code(fn);
        time = seconds_since(start) / 100;
        if (time < best) best = time;
    }
    return best;
}

/* A function is changed while a call it made waits in another thread, which must
 * return into the new code. outer calls middle, middle calls inner, which waits,
 * each on a page of its own. This thread runs them first, so FEX has linked the
 * calls, and the other one gets into middle without a lookup of it. In a quarter
 * of the rounds it called middle itself before. In half of them this thread also
 * ran a jump to middle from the page before, whose block has the return address
 * as well and is the one FEX finds there from then on, while outer still leads
 * to the first. In half of these the page of the jump changes first, which drops
 * only the jump's block: FEX must still find the first one when middle changes,
 * and returns into it must not get slower meanwhile. The jump goes forward, as
 * FEX ends the block at one that goes backward. */
static void return_changed(void)
{
    BYTE *outer = new_pages(PAGE, PAGE_EXECUTE_READWRITE), *jump = new_pages(2 * PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *inner = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *middle = jump + PAGE;
    int i, value, bad[4] = {0, 0, 0, 0};
    struct return_run run;
    LARGE_INTEGER start;
    double before, after;
    HANDLE thread;

    put_branch(outer, 0xe8, middle);
    outer[5] = 0xc3;
    put_branch(middle, 0xe8, inner);
    put_code(middle + 5, 0);
    put_branch(jump, 0xe9, middle);
    put_wait(inner);
    held.go = 1;
    run_code(outer);
    run_code(jump);
    before = call_time(outer);
    FlushInstructionCache(GetCurrentProcess(), jump, PAGE);
    after = call_time(outer);
    /* The thread can have moved to a slower core meanwhile */
    for (i = 1; i < 10 && after > before * RETURN_MAX_RATIO; i++)
    {
        Sleep(20);
        after = call_time(outer);
    }
    if (after > before * RETURN_MAX_RATIO)
        FAIL("a call takes %.0f ns, and %.0f ns after a change of another page", before * 1e9, after * 1e9);
    for (i = 1; i <= RETURN_ROUNDS; i++)
    {
        held.go = 1;
        if (run_code(outer) != i - 1 || run_code(outer) != i - 1) FAIL("round %d: this thread got %ld", i, run_code(outer));
        if (i % 4 >= 2 && run_code(jump) != i - 1) FAIL("round %d: this thread got %ld by the jump", i, run_code(jump));
        run.outer = outer;
        run.middle = i % 4 ? NULL : middle;
        /* The thread's own call of middle doesn't wait, and clears both after it */
        held.go = run.middle != NULL;
        held.waiting = 0;
        if (!(thread = CreateThread(NULL, 0, return_runner, &run, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
        /* The last one waits in the call from outer */
        QueryPerformanceCounter(&start);
        while (held.go || !held.waiting)
        {
            YieldProcessor();
            if (seconds_since(start) > 10) FAIL("round %d: the thread never waits", i);
        }
        if (i % 4 == 3) FlushInstructionCache(GetCurrentProcess(), jump, PAGE);
        value = i;
        memcpy(middle + 6, &value, 4);
        FlushInstructionCache(GetCurrentProcess(), middle, PAGE);
        held.go = 1;
        if (WaitForSingleObject(thread, 10000)) FAIL("round %d: the thread hangs", i);
        CloseHandle(thread);
        if (run.value == i - 1) bad[i % 4]++;
        else if (run.value != i) FAIL("round %d: the thread got %#lx", i, run.value);
    }
    if (bad[0] || bad[1] || bad[2] || bad[3])
        FAIL("the thread returned into the old code %d times, %d times with another block there, %d times after a change "
             "of only that block and %d times after a call of its own", bad[1], bad[2], bad[3], bad[0]);
}

/* mov (addr), %eax */
static void put_load(BYTE *p, const void *addr)
{
    p[0] = 0xa1;
    memcpy(p + 1, &addr, sizeof(addr));
}

/* A call returns into the end of a function so long that FEX's code for it takes
 * more than 1 MB, where a load faults: FAR_INSTS times fnsave, about 146 ARM64
 * instructions each. FEX puts up to 5000 instructions into a block, but ends it
 * after 2227 of these, for their IR, and after 2041 with FEX_SMCCHECKS=full.
 * Nothing here can tell the size of the block: 1900 give 1.06 MB, so once FEX
 * needs less than 138 instructions for an fnsave, as with full precision x87,
 * this passes without testing anything, and needs another instruction. The same
 * goes once FEX ends a block before the load.
 * The return is an entry point of the block and takes the address of the
 * block's start, by which FEX finds the guest's pc for the fault. FEX got a
 * wrong address there, as it made it for another place of the code in its page.
 * Then the same in another thread, for which the load changes during the call,
 * so that FEX reads the address out of the entry point. */
#define FAR_INSTS 1900
static void far_block(void)
{
    BYTE *code = new_pages(FAR_INSTS * 6 + PAGE, PAGE_EXECUTE_READWRITE), *inner = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *state = new_pages(PAGE, PAGE_READWRITE), *bad = new_pages(2 * PAGE, PAGE_NOACCESS), *load = code + FAR_INSTS * 6 + 5;
    struct return_run run = {code, NULL, 0};
    unsigned short control;
    LARGE_INTEGER start;
    HANDLE thread;
    int i;

    asm volatile("fnstcw %0" : "=m"(control));
    for (i = 0; i < FAR_INSTS; i++)
    {
        BYTE *p = code + i * 6;
        LONG disp = sizeof(void *) == 4 ? (LONG)(ULONG_PTR)state : (LONG)(state - (p + 6));

        memcpy(p, "\xdd\x35", 2);
        memcpy(p + 2, &disp, 4);
    }
    put_branch(load - 5, 0xe8, inner);
    put_load(load, bad);
    put_wait(inner);
    set_code(code, FAR_INSTS * 6 + PAGE);
    held.go = 1;
    run_code(code);
    check_fault(AV, load, 0, bad);

    faults = 0;
    held.go = held.waiting = 0;
    if (!(thread = CreateThread(NULL, 0, return_runner, &run, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    QueryPerformanceCounter(&start);
    while (!held.waiting)
    {
        YieldProcessor();
        if (seconds_since(start) > 10) FAIL("the thread never waits");
    }
    put_load(load, bad + PAGE);
    FlushInstructionCache(GetCurrentProcess(), load, 1 + sizeof(void *));
    held.go = 1;
    if (WaitForSingleObject(thread, 10000)) FAIL("the thread hangs");
    CloseHandle(thread);
    check_fault(AV, load, 0, bad + PAGE);
    asm volatile("fninit\nfldcw %0" : : "m"(control));
}

/* Functions with 2700 fnsave, each of which needs about 3.2 KB of IR. FEX's
 * buffer had room for 8 MB, and FEX wrote past its end and crashed. FEX has to
 * end the block earlier, which it does at 7 MB, and go on behind it: each round
 * of the function adds one to eax. In the second function each round also calls,
 * so that it has many entry points, and in the third it jumps over a trap. Once
 * an fnsave needs less than 2.7 KB, as with full precision x87, this passes
 * without testing anything. */
static void long_ir(void)
{
    static const int rounds[] = {900, 900, 675}, saves[] = {3, 3, 4};
    BYTE *code = new_pages(8 * PAGE, PAGE_READWRITE), *inner = new_pages(PAGE, PAGE_READWRITE);
    BYTE *state = new_pages(PAGE, PAGE_READWRITE);
    unsigned short control;
    unsigned int kind;
    int i, j;

    inner[0] = 0xc3;
    protect(inner, PAGE, PAGE_EXECUTE_READ);
    asm volatile("fnstcw %0" : "=m"(control));
    for (kind = 0; kind < sizeof(rounds) / sizeof(rounds[0]); kind++)
    {
        BYTE *p = code;
        DWORD got;

        protect(code, 8 * PAGE, PAGE_READWRITE);
        /* xor %eax, %eax */
        memcpy(p, "\x31\xc0", 2);
        p += 2;
        for (i = 0; i < rounds[kind]; i++)
        {
            for (j = 0; j < saves[kind]; j++, p += 6)
            {
                LONG disp = sizeof(void *) == 4 ? (LONG)(ULONG_PTR)state : (LONG)(state - (p + 6));

                memcpy(p, "\xdd\x35", 2);
                memcpy(p + 2, &disp, 4);
            }
            if (kind == 1)
            {
                put_branch(p, 0xe8, inner);
                p += 5;
            }
            /* add $1, %eax, which leaves the carry clear */
            memcpy(p, "\x83\xc0\x01", 3);
            p += 3;
            if (kind == 2)
            {
                /* jnc over the ud2; ud2 */
                memcpy(p, "\x73\x02\x0f\x0b", 4);
                p += 4;
            }
        }
        *p++ = 0xc3;
        if (p > code + 8 * PAGE) FAIL("the code has %#lx bytes", (unsigned long)(p - code));
        protect(code, 8 * PAGE, PAGE_EXECUTE_READ);
        set_code(code, 8 * PAGE);
        for (i = 0; i < 2; i++)
            if ((got = run_code(code)) != rounds[kind] || faults)
                FAIL("function %u: got %lu, wanted %d, %ld faults, code %#lx at %p", kind, got, rounds[kind], faults,
                     fault_code, (void *)fault_pc);
    }
    asm volatile("fninit\nfldcw %0" : : "m"(control));
}

#ifdef __x86_64__
/* A jump whose target is x64 code in one round and ARM64EC code in the next, at
 * the same address. The jump's block stays, or is dropped by a protect and
 * taken back. It must lead to what is there: FEX must not compile ARM64 code as
 * x64 code. */
static void ec_target(void)
{
    /* The entry thunk: movz w8, #0; ldr x16, .+12; br x16; nop; then the address
     * of FEX's __os_arm64x_dispatch_ret. The function itself is never run. */
    static const DWORD thunk[] = {0x52800008, 0x58000070, 0xd61f0200, 0xd503201f};
    void *(WINAPI *alloc2)(HANDLE, void *, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG)
        = (void *)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "VirtualAlloc2");
    HMODULE fex = GetModuleHandleA("libarm64ecfex.dll");
    FARPROC dispatch_ret = GetProcAddress(fex ? fex : GetModuleHandleA("xtajit64.dll"), "RetToEntryThunk");
    MEM_EXTENDED_PARAMETER ec = {{MemExtendedParameterAttributeFlags}, {MEM_EXTENDED_PARAMETER_EC_CODE}};
    BYTE *base = new_pages(2 * VIEW_SIZE, PAGE_READWRITE), *jump = base + 0x100, *target = base + VIEW_SIZE, *fn = target + 0x100;
    DWORD entry;
    int i;

    if (!alloc2 || !dispatch_ret) FAIL("no VirtualAlloc2 or no RetToEntryThunk");
    /* So that the target can be allocated on its own */
    if (!VirtualFree(base, 0, MEM_RELEASE) || VirtualAlloc(base, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != base)
        FAIL("VirtualAlloc: %lu", GetLastError());
    put_branch(jump, 0xe9, fn);
    protect(base, PAGE, PAGE_EXECUTE_READ);
    for (i = 0; i < EC_TARGET_ROUNDS; i++)
    {
        if (VirtualAlloc(target, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != target) FAIL("VirtualAlloc: %lu", GetLastError());
        put_code(fn, i);
        protect(target, PAGE, PAGE_EXECUTE_READ);
        keep_code(base, jump, i);
        if (!VirtualFree(target, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());

        if (alloc2(NULL, target, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, &ec, 1) != target)
            FAIL("VirtualAlloc2: %lu", GetLastError());
        /* The offset of the entry thunk, with bit 0 set, is before the function */
        memcpy(fn - 4, &(DWORD){0x100 | 1}, 4);
        memcpy(fn + 0x100, thunk, sizeof(thunk));
        entry = thunk[0] | (1000 + i) << 5;
        memcpy(fn + 0x100, &entry, 4);
        memcpy(fn + 0x100 + sizeof(thunk), &dispatch_ret, 8);
        protect(target, PAGE, PAGE_EXECUTE_READ);
        FlushInstructionCache(GetCurrentProcess(), target, PAGE);
        if (i % 2)
        {
            protect(base, PAGE, PAGE_EXECUTE_READWRITE);
            protect(base, PAGE, PAGE_EXECUTE_READ);
        }
        if (run_code(jump) != 1000 + i) FAIL("round %d: %#lx, wanted %#x", i, run_code(jump), 1000 + i);
        if (!VirtualFree(target, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
    }
}
#endif

/* The fastest call of a long function after a protect of its page to prot and
 * back, in seconds, with a write of new bytes in between or without one */
static double kept_time(BYTE *fn, BYTE *last, DWORD prot, BOOL write, int rounds)
{
    double best = 1e9, elapsed;
    LARGE_INTEGER start;
    static int value;
    int i;

    for (i = 0; i < rounds; i++)
    {
        protect(last, 6, prot);
        if (write) memcpy(last + 1, &(int){++value}, 4);
        protect(last, 6, PAGE_EXECUTE_READ);
        QueryPerformanceCounter(&start);
        if (run_code(fn) != value) FAIL("%#lx, wrote %#x", run_code(fn), value);
        elapsed = seconds_since(start);
        /* The first calls after a change compile the function and keep it */
        if (i >= 3 && elapsed < best) best = elapsed;
    }
    return best;
}

/* A long function whose page is made writable and read-only again every round,
 * with the same bytes and with new ones. Compiling it each time also for the
 * same bytes fills FEX's code buffer, and a full buffer drops all code: a game
 * stops for the time its code takes to compile, over and over. So the same
 * bytes must be a lot faster than new ones, also when the page can't run
 * meanwhile, and after a time of new ones, when FEX looks for kept code less
 * often. Measured on an M5 Max, both
 * architectures: 0.003 to 0.006 ms against 0.6 ms, under FEX_SMCCHECKS=full
 * 3.2 ms, a ratio of 150 to 550. A FEX that compiles each time has 0.9 to
 * 1.1. */
static void kept_cost(void)
{
    BYTE *fn = new_pages(4 * PAGE, PAGE_READWRITE), *last = put_long_code(fn, 0);
    double same, noexec, changed, again;

    set_code(fn, 4 * PAGE);
    protect(fn, 4 * PAGE, PAGE_EXECUTE_READ);
    same = kept_time(fn, last, PAGE_EXECUTE_READWRITE, FALSE, KEPT_COST_ROUNDS);
    noexec = kept_time(fn, last, PAGE_READWRITE, FALSE, KEPT_COST_ROUNDS);
    changed = kept_time(fn, last, PAGE_EXECUTE_READWRITE, TRUE, KEPT_COST_ROUNDS);
    again = kept_time(fn, last, PAGE_EXECUTE_READWRITE, FALSE, 3 * KEPT_COST_ROUNDS);
    printf("wine-build smoke test: %s ran %d instructions after a protect in %.3f ms, without execute in %.3f ms, after new bytes in %.3f ms, after a protect again in %.3f ms: ratio %.1f\n",
           ARCH, KEPT_INSTS, same * 1e3, noexec * 1e3, changed * 1e3, again * 1e3, changed / same);
    if (changed < KEPT_MIN_RATIO * same)
        FAIL("the same bytes compile again, ratio %.2f, limit %.1f", changed / same, KEPT_MIN_RATIO);
    if (changed < KEPT_MIN_RATIO * noexec)
        FAIL("the same bytes compile again after no execute, ratio %.2f, limit %.1f", changed / noexec, KEPT_MIN_RATIO);
    if (changed < KEPT_MIN_RATIO * again)
        FAIL("the same bytes compile again after new ones, ratio %.2f, limit %.1f", changed / again, KEPT_MIN_RATIO);
}

static HANDLE new_section(DWORD prot, DWORD size, const char *name)
{
    HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, prot, 0, size, name);

    if (!section) FAIL("CreateFileMapping: %lu", GetLastError());
    return section;
}

static BYTE *map_view(HANDLE section, DWORD access, DWORD offset, SIZE_T size)
{
    BYTE *p = MapViewOfFile(section, access, 0, offset, size);

    if (!p) FAIL("MapViewOfFile: %lu", GetLastError());
    return p;
}

static void unmap_view(void *p)
{
    if (!UnmapViewOfFile(p)) FAIL("UnmapViewOfFile: %lu", GetLastError());
}

static void check_call(const char *what, int round, BYTE *code, int want)
{
    int r = ((int (*)(void))code)();

    if (r != want || faults) FAIL("%s, round %d: returned %d, wanted %d, %ld faults", what, round, r, want, faults);
}

/* Code in an executable view of a section that the program rewrites through a
 * writable view, without FlushInstructionCache, as a JIT that keeps its code
 * W^X in a double-mapped section does (.NET 7 and later): first through a view
 * it keeps, then through one it maps for each write. A write through another
 * view takes no fault on the executable one, so each call must still run the
 * code last written. */
static void alias_view_rx(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    int i;

    set_code(rx, ALIAS_SIZE);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(rw + 0x100, i);
        check_call("view kept", i, rx + 0x100, i);
    }
    unmap_view(rw);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
        put_code(rw + 0x100, -i);
        unmap_view(rw);
        check_call("view mapped for the write", i, rx + 0x100, -i);
    }
    unmap_view(rx);
    CloseHandle(section);
}

/* The same in the layout .NET gives its code heap: a section of reserved
 * pages, mapped executable, a page committed PAGE_EXECUTE_READ through that
 * view, and a writable view of it mapped after the commit. Then the next page,
 * committed once code on the first one ran. */
static void alias_view_reserve(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE | SEC_RESERVE, 4 * ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 4 * ALIAS_SIZE);
    BYTE *code = rx + ALIAS_SIZE, *rw;
    int i, page;

    set_code(rx, 4 * ALIAS_SIZE);
    for (page = 0; page < 2; page++)
    {
        if (!VirtualAlloc(code + page * PAGE, PAGE, MEM_COMMIT, PAGE_EXECUTE_READ))
            FAIL("VirtualAlloc: %lu", GetLastError());
        rw = map_view(section, FILE_MAP_WRITE, ALIAS_SIZE, ALIAS_SIZE);
        for (i = 1; i <= ALIAS_ROUNDS; i++)
        {
            put_code(rw + page * PAGE, i);
            check_call(page ? "second page" : "first page", i, code + page * PAGE, i);
        }
        unmap_view(rw);
    }
    unmap_view(rx);
    CloseHandle(section);
}

/* An executable and writable view whose code the program rewrites through
 * another view and through the view itself. FEX traps writes to the
 * executable view in its default mode, which the writes through the other
 * view never hit. */
static void alias_view_rwx(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    BYTE *rwx = map_view(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    int i;

    set_code(rwx, ALIAS_SIZE);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(rw + 0x100, i);
        check_call("other view", i, rwx + 0x100, i);
        put_code(rwx + 0x100, -i);
        check_call("own view", i, rwx + 0x100, -i);
    }
    unmap_view(rw);
    unmap_view(rwx);
    CloseHandle(section);
}

/* An executable view whose writer flushes the instruction cache after each
 * write through a writable view, as .NET's JIT does. FEX checks the view's
 * code until the first flush and, as the process's writers flush, no view's
 * code from then on, when each flush drops the code of the range written. Each
 * call must run the code last written, the first one before any flush
 * included. This changes the process for good, so the case runs after every
 * case that needs a view's code checked. */
static void alias_view_flush(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    int i;

    set_code(rx, ALIAS_SIZE);
    put_code(rw + 0x100, 1);
    check_call("before the first flush", 1, rx + 0x100, 1);
    for (i = 2; i <= ALIAS_ROUNDS; i++)
    {
        put_code(rw + 0x100, i);
        if (!FlushInstructionCache(GetCurrentProcess(), rx + 0x100, 6))
            FAIL("FlushInstructionCache: %lu", GetLastError());
        check_call("after a flush", i, rx + 0x100, i);
    }
    unmap_view(rw);
    unmap_view(rx);
    CloseHandle(section);
}

/* After a flush on one view, a second view's code is no longer checked either:
 * the process's writers flush. Its code written through another view without
 * a flush may run old or new then; once its writer flushes, the new code must
 * run. Runs after alias_view_flush, as it changes the process the same way. */
static void alias_view_flush_scope(void)
{
    HANDLE first = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    HANDLE second = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    BYTE *rx1 = map_view(first, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw1 = map_view(first, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    BYTE *rx2 = map_view(second, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw2 = map_view(second, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    int i, r;

    code_lo = (ULONG_PTR)min(rx1, rx2);
    code_hi = (ULONG_PTR)max(rx1, rx2) + ALIAS_SIZE;
    put_code(rw1 + 0x100, 1);
    if (!FlushInstructionCache(GetCurrentProcess(), rx1 + 0x100, 6))
        FAIL("FlushInstructionCache: %lu", GetLastError());
    check_call("flushed view", 1, rx1 + 0x100, 1);
    put_code(rw2 + 0x100, 0);
    if (!FlushInstructionCache(GetCurrentProcess(), rx2 + 0x100, 6))
        FAIL("FlushInstructionCache: %lu", GetLastError());
    check_call("second view", 0, rx2 + 0x100, 0);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(rw2 + 0x100, i);
        r = ((int (*)(void))(rx2 + 0x100))();
        if ((r != i && r != i - 1) || faults)
            FAIL("second view without a flush, round %d: returned %d, wanted %d or %d, %ld faults", i, r, i - 1, i, faults);
        if (!FlushInstructionCache(GetCurrentProcess(), rx2 + 0x100, 6))
            FAIL("FlushInstructionCache: %lu", GetLastError());
        check_call("second view after its flush", i, rx2 + 0x100, i);
        put_code(rw1 + 0x100, -i);
        if (!FlushInstructionCache(GetCurrentProcess(), rx1 + 0x100, 6))
            FAIL("FlushInstructionCache: %lu", GetLastError());
        check_call("flushed view", i, rx1 + 0x100, -i);
    }
    unmap_view(rw2);
    unmap_view(rx2);
    unmap_view(rw1);
    unmap_view(rx1);
    CloseHandle(second);
    CloseHandle(first);
}

/* An executable and writable view written with WriteProcessMemory into this
 * process, whose flush kernelbase makes, then through another view without a
 * flush. That flush is not the writer's, so FEX must keep checking the view's
 * code, and each call must run the code last written. */
static void alias_view_wpm(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, NULL);
    BYTE *rwx = map_view(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    BYTE code[6];
    SIZE_T written;
    int i;

    set_code(rwx, ALIAS_SIZE);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(code, i);
        if (!WriteProcessMemory(GetCurrentProcess(), rwx + 0x100, code, sizeof(code), &written) || written != sizeof(code))
            FAIL("WriteProcessMemory: %lu", GetLastError());
        check_call("WriteProcessMemory", i, rwx + 0x100, i);
        put_code(rw + 0x100, -i);
        check_call("other view", i, rwx + 0x100, -i);
    }
    unmap_view(rw);
    unmap_view(rwx);
    CloseHandle(section);
}

/* Code in an executable view of a named section that section_child rewrites
 * through a view of its own */
static void alias_view_child(void)
{
    char name[64];
    HANDLE section;
    BYTE *rx, *rw;

    snprintf(name, sizeof(name), "fex-smoke-section-%lu", GetCurrentProcessId());
    section = new_section(PAGE_EXECUTE_READWRITE, ALIAS_SIZE, name);
    rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    set_code(rx, ALIAS_SIZE);
    put_code(rw + 0x100, 1);
    check_call("before the child's write", 1, rx + 0x100, 1);
    run_child("section_child", (void *)0x100);
    check_call("after the child's write", 1, rx + 0x100, 3);
    unmap_view(rw);
    unmap_view(rx);
    CloseHandle(section);
}

/* Wine's answer for a view, MemoryWineSharedWrite: whether anything but the view
 * can write its pages, now or later. FEX asks once for the code it compiles
 * from a view and checks it only if so. */
static void check_shared_write(const char *what, void *view, ULONG want)
{
    typedef LONG (WINAPI *query_memory_fn)(HANDLE, const void *, ULONG, void *, SIZE_T, SIZE_T *);
    query_memory_fn query = (query_memory_fn)ntdll_func("NtQueryVirtualMemory");
    ULONG shared = ~0u;
    LONG status = query(GetCurrentProcess(), view, 1100, &shared, sizeof(shared), NULL);

    if (status) FAIL("%s: the query of the view returned %#lx", what, status);
    if (shared != want) FAIL("%s: Wine answers %lu for the view, wanted %lu", what, shared, want);
}

/* A section with the code mov eax, 0; ret at 0x100 of each ALIAS_SIZE bytes, and
 * no view */
static HANDLE new_code_section(DWORD size, const char *name)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, size, name);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, size);
    DWORD offset;

    for (offset = 0; offset < size; offset += ALIAS_SIZE) put_code(rw + offset + 0x100, 0);
    unmap_view(rw);
    return section;
}

/* Rewrites the code of <rx> through <rw> without flushes */
static void check_rewrites(const char *what, BYTE *rx, BYTE *rw)
{
    int i;

    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(rw + 0x100, i);
        check_call(what, i, rx + 0x100, i);
    }
}

/* The section's handle is closed before its code first runs, and both views
 * stay: a write through the writable one must be seen */
static void alias_view_closed(void)
{
    HANDLE section = new_code_section(ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);

    CloseHandle(section);
    set_code(rx, ALIAS_SIZE);
    check_call("before the writes", 0, rx + 0x100, 0);
    check_rewrites("handle closed", rx, rw);
    check_shared_write("handle closed", rx, 1);
    unmap_view(rw);
    unmap_view(rx);
}

/* No view can write the code when it first runs, but the section is still open:
 * the program maps the writable view later */
static void alias_view_late(void)
{
    HANDLE section = new_code_section(ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rw;

    set_code(rx, ALIAS_SIZE);
    check_call("before the writable view", 0, rx + 0x100, 0);
    check_shared_write("before the writable view", rx, 1);
    rw = map_view(section, FILE_MAP_WRITE, 0, ALIAS_SIZE);
    CloseHandle(section);
    check_rewrites("writable view mapped later", rx, rw);
    unmap_view(rw);
    unmap_view(rx);
}

/* Maps an executable view of a section and starts writer_child, which maps a
 * writable one. No handle of the section is left in either process then. */
static BYTE *start_writer_child(HANDLE *go_event, HANDLE *done_event, HANDLE *child)
{
    HANDLE section;
    char name[64];
    BYTE *rx;

    snprintf(name, sizeof(name), "fex-smoke-go-%lu", GetCurrentProcessId());
    if (!(*go_event = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-done-%lu", GetCurrentProcessId());
    if (!(*done_event = CreateEventA(NULL, FALSE, FALSE, name))) FAIL("CreateEvent: %lu", GetLastError());
    snprintf(name, sizeof(name), "fex-smoke-section-%lu", GetCurrentProcessId());
    section = new_code_section(ALIAS_SIZE, name);
    rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    *child = start_child("writer_child", (void *)0x100);
    if (WaitForSingleObject(*done_event, 20000)) FAIL("the writer_child did not map its view");
    CloseHandle(section);
    if (OpenFileMappingA(FILE_MAP_READ, FALSE, name)) FAIL("the section still has its name");
    set_code(rx, ALIAS_SIZE);
    return rx;
}

/* The only view that can write the code is one of writer_child */
static void alias_view_child_writer(void)
{
    HANDLE go_event, done_event, child;
    BYTE *rx = start_writer_child(&go_event, &done_event, &child);

    check_call("before the child's write", 1, rx + 0x100, 0);
    check_shared_write("before the child's write", rx, 1);
    SetEvent(go_event);
    if (WaitForSingleObject(done_event, 20000)) FAIL("the writer_child did not write");
    check_call("after the child's write", 1, rx + 0x100, 3);
    SetEvent(go_event);
    if (WaitForSingleObject(done_event, 20000)) FAIL("the writer_child did not unmap its view");
    check_shared_write("after the child's unmap", rx, 0);
    check_call("after the child's unmap", 1, rx + 0x100, 3);
    end_child("writer_child", child);
    unmap_view(rx);
    CloseHandle(go_event);
    CloseHandle(done_event);
}

/* writer_child is terminated with its view mapped. Its threads may still run for
 * a moment after its process handle is signaled, so Wine must not say that
 * nothing can write the code. */
static void alias_view_child_ended(void)
{
    HANDLE go_event, done_event, child;
    BYTE *rx = start_writer_child(&go_event, &done_event, &child);

    if (!TerminateProcess(child, 0)) FAIL("TerminateProcess: %lu", GetLastError());
    end_child("writer_child", child);
    check_shared_write("after the child's end", rx, 1);
    check_call("after the child's end", 1, rx + 0x100, 0);
    unmap_view(rx);
    CloseHandle(go_event);
    CloseHandle(done_event);
}

/* Two halves of a closed section, each with an executable view, and a writable
 * view of the second: only the code of the second half can be written */
static void alias_view_overlap(void)
{
    HANDLE section = new_code_section(2 * ALIAS_SIZE, NULL);
    BYTE *rx1 = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rx2 = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, ALIAS_SIZE, ALIAS_SIZE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, ALIAS_SIZE, ALIAS_SIZE);
    BYTE *both;

    code_lo = (ULONG_PTR)min(rx1, rx2);
    code_hi = (ULONG_PTR)max(rx1, rx2) + ALIAS_SIZE;
    both = map_view(section, FILE_MAP_WRITE, 0, 2 * ALIAS_SIZE);
    CloseHandle(section);
    check_shared_write("first half, with a view of both", rx1, 1);
    unmap_view(both);
    check_shared_write("first half", rx1, 0);
    check_call("first half", 0, rx1 + 0x100, 0);
    check_call("second half before the writes", 0, rx2 + 0x100, 0);
    check_shared_write("second half", rx2, 1);
    check_rewrites("second half", rx2, rw);
    check_call("first half after the writes", 0, rx1 + 0x100, 0);
    unmap_view(rw);
    unmap_view(rx2);
    unmap_view(rx1);
}

static volatile LONG lost_writes;

static DWORD WINAPI copy_page_writer(void *arg)
{
    volatile LONG *p = arg;
    LONG n = 0;
    int i;

    while (!stop)
    {
        *p = ++n;
        for (i = 0; i < 20 && *p == n; i++);
        if (i < 20) lost_writes++;
    }
    return 0;
}

/* Repeats a protect to a copy-on-write protection the page already has, while
 * another thread writes the page: no write may get lost. */
static void copy_protect_race(const char *what, BYTE *page, DWORD prot)
{
    volatile LONG *p = (volatile LONG *)(page + 0x200);
    DWORD start;
    HANDLE thread;

    *p = 0;
    lost_writes = stop = 0;
    thread = CreateThread(NULL, 0, copy_page_writer, (void *)p, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    while (!*p) YieldProcessor();
    for (start = GetTickCount(); GetTickCount() - start < ALIAS_RACE_MS;) protect(page, PAGE, prot);
    stop = 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (lost_writes) FAIL("%s: a repeated protect lost %ld writes of another thread", what, lost_writes);
}

/* The only other view of a closed section is executable or readable, not
 * writable. Setting it to a copy-on-write protection, as WriteProcessMemory
 * does, lets it be written, into a private copy of the page: the section, and
 * the code a call through the first view runs, must stay as they are. Setting
 * the protection again must keep what other threads write to the page. */
static void alias_view_copy_protect(void)
{
    static const struct
    {
        const char *what;
        DWORD access, prot;
    } writers[] =
    {
        {"WriteProcessMemory into an executable view", FILE_MAP_READ | FILE_MAP_EXECUTE, 0},
        {"executable view set to PAGE_EXECUTE_WRITECOPY", FILE_MAP_READ | FILE_MAP_EXECUTE, PAGE_EXECUTE_WRITECOPY},
        {"readable view set to PAGE_WRITECOPY", FILE_MAP_READ, PAGE_WRITECOPY},
    };
    BYTE *rx, *other, code[6];
    HANDLE section;
    SIZE_T written;
    unsigned int n;
    int i;

    for (n = 0; n < ARRAYSIZE(writers); n++)
    {
        section = new_code_section(ALIAS_SIZE, NULL);
        rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
        other = map_view(section, writers[n].access, 0, ALIAS_SIZE);
        CloseHandle(section);
        set_code(rx, ALIAS_SIZE);
        check_call(writers[n].what, 0, rx + 0x100, 0);
        if (writers[n].prot) protect(other, PAGE, writers[n].prot);
        for (i = 1; i <= ALIAS_ROUNDS; i++)
        {
            put_code(code, i);
            if (writers[n].prot) memcpy(other + 0x100, code, sizeof(code));
            else if (!WriteProcessMemory(GetCurrentProcess(), other + 0x100, code, sizeof(code), &written)
                     || written != sizeof(code))
                FAIL("%s: %lu", writers[n].what, GetLastError());
            if (memcmp(other + 0x100, code, sizeof(code))) FAIL("%s: the view does not hold write %d", writers[n].what, i);
            if (!memcmp(rx + 0x100, code, sizeof(code))) FAIL("%s: write %d reached the section", writers[n].what, i);
            check_call(writers[n].what, i, rx + 0x100, 0);
        }
        if (writers[n].prot) copy_protect_race(writers[n].what, other, writers[n].prot);
        unmap_view(other);
        unmap_view(rx);
    }
}

/* Nothing but the view itself can write the code: the section is closed and its
 * writable view unmapped, as a loader does that unpacks a program into a
 * section. Wine must answer so, or FEX checks code that cannot change. The view
 * cannot be made writable. What still changes its code goes through the view,
 * where FEX must see it: WriteProcessMemory, and writes after a protect to
 * PAGE_EXECUTE_WRITECOPY. */
static void alias_view_no_writer(void)
{
    HANDLE section = new_code_section(ALIAS_SIZE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE *rwx = map_view(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    BYTE code[6];
    SIZE_T written;
    DWORD old;
    int i;

    set_code(rx, ALIAS_SIZE);
    check_shared_write("open section", rx, 1);
    CloseHandle(section);
    check_shared_write("closed section", rx, 1);
    unmap_view(rwx);
    check_shared_write("no writer", rx, 0);
    check_call("no writer", 0, rx + 0x100, 0);
    if (VirtualProtect(rx, PAGE, PAGE_EXECUTE_READWRITE, &old)) FAIL("the view was made PAGE_EXECUTE_READWRITE");
    if (VirtualProtect(rx, PAGE, PAGE_READWRITE, &old)) FAIL("the view was made PAGE_READWRITE");
    check_call("after the refused protects", 0, rx + 0x100, 0);
    for (i = 1; i <= ALIAS_ROUNDS; i++)
    {
        put_code(code, i);
        if (!WriteProcessMemory(GetCurrentProcess(), rx + 0x100, code, sizeof(code), &written) || written != sizeof(code))
            FAIL("WriteProcessMemory: %lu", GetLastError());
        check_call("WriteProcessMemory into the view", i, rx + 0x100, i);
    }
    protect(rx, PAGE, PAGE_EXECUTE_WRITECOPY);
    check_rewrites("own write after PAGE_EXECUTE_WRITECOPY", rx, rx);
    protect(rx, PAGE, PAGE_WRITECOPY);
    put_code(rx + 0x100, -1);
    protect(rx, PAGE, PAGE_EXECUTE_READ);
    check_call("own write under PAGE_WRITECOPY", 1, rx + 0x100, -1);
    check_shared_write("after the view's own writes", rx, 0);
    unmap_view(rx);

    /* The same for an executable and writable view that is the only one */
    section = new_code_section(ALIAS_SIZE, NULL);
    rwx = map_view(section, FILE_MAP_WRITE | FILE_MAP_EXECUTE, 0, ALIAS_SIZE);
    CloseHandle(section);
    set_code(rwx, ALIAS_SIZE);
    check_shared_write("only view", rwx, 0);
    check_rewrites("own write of the only view", rwx, rwx);
    unmap_view(rwx);
}

/* mov eax, a random value, then a random mix of add eax and sub eax with random
 * values, and ret, <insts> instructions in all. Returns what the code returns.
 * The mix makes the code new to FEX's disk cache, which finds 64-bit code again
 * when only its 32-bit immediates differ. */
static DWORD put_adds(BYTE *p, unsigned int insts)
{
    DWORD value, sum = 0;
    unsigned int i, sub;

    for (i = 0; i < insts - 1; i++, p += 5)
    {
        value = (DWORD)rand() << 16 ^ (DWORD)rand();
        sub = i && rand() & 0x100;
        p[0] = !i ? 0xb8 : sub ? 0x2d : 0x05;
        memcpy(p + 1, &value, 4);
        sum += sub ? 0 - value : value;
    }
    *p = 0xc3;
    return sum;
}

/* Times the first call of COST_INSTS instructions as one function, and of as
 * many as COST_PARTS functions, and fails when the one takes much longer: the
 * time FEX takes to compile code must not grow faster than the code. The code
 * is written through <writable>, <code> itself for private memory. Each round
 * has random code of its own at addresses that never ran, so that none finds a
 * translation, and the fastest round counts. Both sides compile the same number
 * of instructions, so a slow or busy machine slows both alike. */
static void compile_growth(const char *what, BYTE *code, BYTE *writable)
{
    static DWORD want[COST_ROUNDS][1 + COST_PARTS];
    double whole = 1e9, parts = 1e9, elapsed;
    unsigned int round, i;
    DWORD got[1 + COST_PARTS];
    LARGE_INTEGER start;
    BYTE *p;

    for (round = 0; round < COST_ROUNDS; round++)
    {
        p = writable + round * COST_STRIDE;
        want[round][0] = put_adds(p, COST_INSTS);
        for (i = 0; i < COST_PARTS; i++)
            want[round][1 + i] = put_adds(p + COST_STRIDE / 2 + i * COST_PART_STRIDE, COST_INSTS / COST_PARTS);
    }
    if (code == writable) protect(code, COST_ROUNDS * COST_STRIDE, PAGE_EXECUTE_READ);
    set_code(code, COST_ROUNDS * COST_STRIDE);

    for (round = 0; round < COST_ROUNDS; round++)
    {
        p = code + round * COST_STRIDE;
        QueryPerformanceCounter(&start);
        got[0] = ((DWORD (*)(void))p)();
        elapsed = seconds_since(start);
        if (elapsed < whole) whole = elapsed;
        QueryPerformanceCounter(&start);
        for (i = 0; i < COST_PARTS; i++)
            got[1 + i] = ((DWORD (*)(void))(p + COST_STRIDE / 2 + i * COST_PART_STRIDE))();
        elapsed = seconds_since(start);
        if (elapsed < parts) parts = elapsed;
        for (i = 0; i <= COST_PARTS; i++)
            if (got[i] != want[round][i] || faults)
                FAIL("%s, round %u, function %u: returned %#lx, wanted %#lx, %ld faults", what, round, i, got[i],
                     want[round][i], faults);
    }
    printf("wine-build smoke test: %s compiled %d instructions of a %s in %.2f ms as one function, in %.2f ms as %d: ratio %.2f\n",
           ARCH, COST_INSTS, what, whole * 1e3, parts * 1e3, COST_PARTS, whole / parts);
    if (whole > COST_MAX_RATIO * parts)
        FAIL("%s: compile time grows faster than the code, ratio %.2f, limit %.1f", what, whole / parts, COST_MAX_RATIO);
}

/* First calls of code in private executable memory, whose blocks don't check
 * their instructions, and of code in an executable view of a section with a
 * writable view and no flush, whose blocks do. Such a block has an exit for
 * each instruction, and a FEX that walks the list of blocks to append each
 * exit takes a time that grows with the square of the block's length: a game's
 * packed loader then starts in minutes, not seconds. Under FEX_SMCCHECKS=full
 * all code checks its instructions.
 * Measured on an M5 Max, both architectures, default mode and
 * FEX_SMCCHECKS=full, one copy, 8 at once, and 8 beside 18 busy loops: with
 * linear cost the one function takes 0.87 to 1.09 times as long as the eight,
 * 3.3 to 4.9 ms with checks and 0.8 to 1.1 ms without. With the walk it takes
 * 6.8 to 9 times as long, 37 to 53 ms against 5.3 to 6.6 ms. The limit of 2.5
 * is over twice the highest ratio of the one and under half the lowest of the
 * other. */
static void compile_cost(void)
{
    HANDLE section = new_section(PAGE_EXECUTE_READWRITE, COST_ROUNDS * COST_STRIDE, NULL);
    BYTE *rx = map_view(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, COST_ROUNDS * COST_STRIDE);
    BYTE *rw = map_view(section, FILE_MAP_WRITE, 0, COST_ROUNDS * COST_STRIDE);
    BYTE *private = new_pages(COST_ROUNDS * COST_STRIDE, PAGE_READWRITE);

    compile_growth("private page range", private, private);
    compile_growth("section view", rx, rw);
    unmap_view(rw);
    unmap_view(rx);
    CloseHandle(section);
    if (!VirtualFree(private, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
}

/* the fastest of STORE_ROUNDS rounds of STORE_CALLS calls of a counter, in
 * seconds, after as many calls that are not timed */
static double counter_time(BYTE *fn, const DWORD *counter)
{
    double best = 1e9, elapsed;
    LARGE_INTEGER start;
    unsigned int round, i;
    ULONG_PTR ax;

    for (round = 0; round <= STORE_ROUNDS; round++)
    {
        QueryPerformanceCounter(&start);
        for (i = 0; i < STORE_CALLS; i++) asm volatile("call *%[fn]" : "=a"(ax) : [fn] "r"(fn) : "memory", "cc");
        elapsed = seconds_since(start);
        if (round && elapsed < best) best = elapsed;
    }
    if (*counter != STORE_ROUNDS * STORE_CALLS + STORE_CALLS)
        FAIL("the counter is %lu after %d calls", *counter, STORE_ROUNDS * STORE_CALLS + STORE_CALLS);
    return best;
}

/* A counter on the page of the code that increments it, as a patch DLL's hook
 * has it, against one on a data page. FEX write-protects a page it compiled
 * code from, so each store there costs a fault, an invalidation and a compile,
 * until FEX leaves the page writable and lets its code check itself. A FEX that
 * goes on trapping the page takes tens of microseconds for every store.
 * Measured like compile_cost: stores beside code take 0.7 to 2.2 times as long
 * as on a data page, 2000 of them 0.005 to 0.015 ms, and 7800 to 22000 times as
 * long, 55 to 111 ms, when the page stays trapped. The limit of 50 is over 20
 * times the highest ratio of the one and under a hundredth of the lowest of the
 * other. */
static void store_cost(void)
{
    BYTE *shared = new_pages(PAGE, PAGE_EXECUTE_READWRITE), *code = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *data = new_pages(PAGE, PAGE_READWRITE);
    double beside, apart;

    put_counter(shared, shared + 0x800);
    put_counter(code, data);
    set_code(shared, PAGE);
    beside = counter_time(shared, (DWORD *)(shared + 0x800));
    apart = counter_time(code, (DWORD *)data);
    printf("wine-build smoke test: %s stored %d times beside code in %.3f ms, on a data page in %.3f ms: ratio %.2f\n",
           ARCH, STORE_CALLS, beside * 1e3, apart * 1e3, beside / apart);
    if (beside > STORE_MAX_RATIO * apart)
        FAIL("stores beside code keep faulting, ratio %.2f, limit %.1f", beside / apart, STORE_MAX_RATIO);
    if (!VirtualFree(shared, 0, MEM_RELEASE) || !VirtualFree(code, 0, MEM_RELEASE) || !VirtualFree(data, 0, MEM_RELEASE))
        FAIL("VirtualFree: %lu", GetLastError());
}

/* calls each of the READ_FUNCS functions once and returns the time, in seconds */
static double call_all(BYTE *code, DWORD want)
{
    LARGE_INTEGER start;
    unsigned int i;
    DWORD sum = 0;
    double elapsed;

    QueryPerformanceCounter(&start);
    for (i = 0; i < READ_FUNCS; i++) sum += ((DWORD (*)(void))(code + i * READ_STRIDE))();
    elapsed = seconds_since(start);
    if (sum != want || faults) FAIL("the functions returned %#lx in all, wanted %#lx, %ld faults", sum, want, faults);
    return elapsed;
}

/* Calls of compiled code after file reads that write no code, against calls
 * before them: a read of no bytes into a NULL buffer and one into a buffer on
 * the stack. FEX drops the code of the range a read wrote and takes a NULL
 * address to mean all code, as FlushInstructionCache does, so a FEX that treats
 * the first read like any other compiles everything again after each one. Each
 * round has functions of its own: FEX keeps a block compiled after a drop, and
 * maps it again after the next one in a fraction of the time.
 * Measured like compile_cost: the calls take 0.88 to 1.1 times as long after the
 * reads, 0.03 to 0.12 ms, and 48 to 147 times as long, 4.5 to 27 ms, when the
 * code went. The limit of 10 is 9 times the highest ratio of the one and under a
 * quarter of the lowest of the other. */
static void read_cost(void)
{
    const DWORD round_size = READ_FUNCS * READ_STRIDE;
    BYTE *code = new_pages(READ_COST_ROUNDS * round_size, PAGE_READWRITE), *p;
    double plain = 1e9, after = 1e9, elapsed;
    char path[MAX_PATH], buf[512];
    unsigned int i;
    HANDLE file;
    DWORD size, want[READ_COST_ROUNDS] = {0};

    for (i = 0; i < READ_COST_ROUNDS * READ_FUNCS; i++) want[i / READ_FUNCS] += put_adds(code + i * READ_STRIDE, READ_INSTS);
    protect(code, READ_COST_ROUNDS * round_size, PAGE_EXECUTE_READ);
    set_code(code, READ_COST_ROUNDS * round_size);
    if (!GetModuleFileNameA(NULL, path, sizeof(path))) FAIL("GetModuleFileName: %lu", GetLastError());
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) FAIL("CreateFile: %lu", GetLastError());

    for (i = 0; i < READ_COST_ROUNDS; i++)
    {
        p = code + i * round_size;
        call_all(p, want[i]);
        if ((elapsed = call_all(p, want[i])) < plain) plain = elapsed;
        if (!ReadFile(file, NULL, 0, &size, NULL) || size) FAIL("ReadFile of no bytes: %lu", GetLastError());
        if (!ReadFile(file, buf, sizeof(buf), &size, NULL) || !size) FAIL("ReadFile: %lu", GetLastError());
        if ((elapsed = call_all(p, want[i])) < after) after = elapsed;
    }
    printf("wine-build smoke test: %s called %d functions in %.3f ms, after two file reads in %.3f ms: ratio %.2f\n",
           ARCH, READ_FUNCS, plain * 1e3, after * 1e3, after / plain);
    if (after > READ_MAX_RATIO * plain)
        FAIL("a file read into no code dropped compiled code, ratio %.2f, limit %.1f", after / plain, READ_MAX_RATIO);
    CloseHandle(file);
    if (!VirtualFree(code, 0, MEM_RELEASE)) FAIL("VirtualFree: %lu", GetLastError());
}

/* Window-proc callbacks between stores into the code's own page from a block
 * with spill slots. The block's entry lowers the 64-bit sp by its spill area,
 * and FEX runs the store again from the top of its dispatcher loop, which must
 * go on at the sp the dispatcher entered the loop with: each callback's 64-bit
 * frame is then where the first one was, as in callback_depth_retry. Eight
 * loads and an fxam between two reads of the status word keep more values live
 * than FEX has registers for in 32-bit code, so the block spills. */
#define SPILL_STORE 6
static const BYTE spill_code[] =
{
    0x88, 0x80, 0x00, 0x08, 0x00, 0x00, /* mov %al, 0x800(%eax), SPILL_STORE bytes */
    0xd9, 0x01,                         /* flds (%ecx) */
    0xd9, 0x41, 0x04,                   /* flds 4(%ecx) */
    0xd9, 0x41, 0x08,                   /* flds 8(%ecx) */
    0xd9, 0x41, 0x0c,                   /* flds 12(%ecx) */
    0xd9, 0x41, 0x10,                   /* flds 16(%ecx) */
    0xd9, 0x41, 0x14,                   /* flds 20(%ecx) */
    0xd9, 0x41, 0x18,                   /* flds 24(%ecx) */
    0xd9, 0x41, 0x1c,                   /* flds 28(%ecx) */
    0xdf, 0xe0,                         /* fnstsw %ax */
    0xd9, 0xe5,                         /* fxam */
    0xdf, 0xe0,                         /* fnstsw %ax */
    0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8, /* fstp %st(0), eight times */
    0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8,
    0xc3,                               /* ret */
};
static const float spill_values[8] = {1, 2, 3, 4, 5, 6, 7, 8};

static void inline_smc_depth(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    HWND hwnd = depth_window();
    ULONG_PTR ax, cx;
    WORD fsw;
    int i;

    memcpy(page, spill_code, sizeof(spill_code));
    set_code(page, PAGE);
    for (i = 0; i < DEPTH_ROUNDS; i++)
    {
        callback_depth_send(hwnd, i);
        ax = (ULONG_PTR)page;
        cx = (ULONG_PTR)spill_values;
        asm volatile("call *%[fn]\n\tfnstsw %[fsw]" : "+a"(ax), "+c"(cx), [fsw] "=m"(fsw) : [fn] "d"(page) : "memory");
        /* fxam of the 8: positive and normal, C3 C2 C1 C0 = 0 1 0 0, with TOP 0 */
        if ((ax & 0x7f00) != 0x0400 || (fsw & 0x3800))
            FAIL("call %d: status word %#lx at the fxam, TOP %d after the call", i, (unsigned long)ax & 0xffff,
                 (fsw >> 11) & 7);
    }
    callback_depth_send(hwnd, DEPTH_ROUNDS);
    if (faults) FAIL("%ld faults, [0]=%p [1]=%p pc %p", faults, (void *)fault_info0, (void *)fault_info1, (void *)fault_pc);
    check_depths();
    pDestroyWindow(hwnd);
}

/* The same block from its first load, without the store, runs in a loop on a
 * thread that this one suspends and resumes. FEX stops the thread at the start
 * of a block, after the block's entry lowered the 64-bit sp, and resumes it
 * from the top of its dispatcher loop as for the store. The thread's callbacks
 * before and after the suspends must run at the same depth. */
#define SUSPEND_ROUNDS 256

static volatile LONG spill_stop, spill_started;

static DWORD WINAPI spill_loop(void *code)
{
    HWND hwnd = depth_window();
    ULONG_PTR ax, cx;

    callback_depth_send(hwnd, 0);
    spill_started = 1;
    while (!spill_stop)
    {
        ax = 0;
        cx = (ULONG_PTR)spill_values;
        asm volatile("call *%[fn]" : "+a"(ax), "+c"(cx) : [fn] "d"(code) : "memory");
    }
    callback_depth_send(hwnd, 1);
    pDestroyWindow(hwnd);
    return 0;
}

static void suspend_depth(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    HANDLE thread;
    int i;

    memcpy(page, spill_code + SPILL_STORE, sizeof(spill_code) - SPILL_STORE);
    protect(page, PAGE, PAGE_EXECUTE_READ);
    spill_stop = spill_started = 0;
    thread = CreateThread(NULL, 0, spill_loop, page, 0, NULL);
    if (!thread) FAIL("CreateThread: %lu", GetLastError());
    while (!spill_started) Sleep(1);
    for (i = 0; i < SUSPEND_ROUNDS; i++)
    {
        if (SuspendThread(thread) == (DWORD)-1) FAIL("SuspendThread %d: %lu", i, GetLastError());
        if (ResumeThread(thread) == (DWORD)-1) FAIL("ResumeThread %d: %lu", i, GetLastError());
        Sleep(1);
    }
    spill_stop = 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (!depths[0] || !depths[1]) FAIL("no callback");
    if (depths[1] != depths[0])
        FAIL("the callback after %d suspends ran %lld bytes deeper than the one before", SUSPEND_ROUNDS,
             (long long)(depths[0] - depths[1]));
}

/* Pieces of code that a thread goes round in while this one suspends it. Only
 * indirect jumps, calls and returns lead from one to the next, so FEX can stop
 * the thread nowhere but at the entry point of a block. There ecx has the number
 * of the piece, and ST(0) or MM0, and YMM0 have the values for that number,
 * which the thread's context must show with the address of the piece. The pieces
 * check them too, as the context lacks the upper half of YMM0. Each loads the
 * values for the next one while FEX has them in host registers, and then from
 * memory: that load can fault, so FEX records where the values are. Two pieces
 * are one block of FEX with two entry points, the second behind a call of ret.
 * edx has ring_data. */
#define RING_PIECES 8
#define RING_ROUNDS 300
#define RING_MAX_ROUNDS 20000

static struct
{
    DWORD ymm[RING_PIECES][8];    /*   0 */
    ULONGLONG mm[RING_PIECES];    /* 256 */
    int st[RING_PIECES];          /* 320 */
    volatile LONG stop;           /* 352 */
    volatile LONG count;          /* 356 */
    volatile LONG bad;            /* 360 */
} __attribute__((aligned(32))) ring_data;

#ifdef __x86_64__
#define RING_POINTER ".quad "
#define RING_ADDRESS(label) "lea " label "(%rip), %rax\n\t"
#else
#define RING_POINTER ".long "
#define RING_ADDRESS(label) "mov $" label ", %eax\n\t"
#endif
#define RING_AT(offset) #offset "(" VECTOR_REG("dx") ")"
#define RING_X87_CHECK(n) "fildl " RING_AT(320+4*n) "\n\tfucomip %st(1), %st\n\tjne 7b\n\tjp 7b\n\t"
#define RING_X87_LOAD(n) "fildl " RING_AT(320+4*n) "\n\tfstp %st(1)\n\t"
#define RING_MMX_CHECK(n) "movq %mm0, %mm1\n\tpcmpeqd " RING_AT(256+8*n) ", %mm1\n\tpmovmskb %mm1, %eax\n\tcmp $0xff, %eax\n\tjne 7b\n\t"
#define RING_MMX_LOAD(n) "movq " RING_AT(256+8*n) ", %mm0\n\t"
#define RING_PIECE(name, n, next, check, load)                                                              \
    #name "_" #n ":\n\tcmp $" #n ", %ecx\n\tjne 7b\n\t" check(n)                                            \
    "vxorps " RING_AT(32*n) ", %ymm0, %ymm1\n\tvptest %ymm1, %ymm1\n\tjnz 7b\n\t"                           \
    load(next) "vmovups " RING_AT(32*next) ", %ymm0\n\tmov $" #next ", %ecx\n\tmov " RING_AT(356) ", %eax\n\t"
#define RING_PAIR(name, n, second, next, to, check, load)                                                   \
    RING_PIECE(name, n, second, check, load) RING_ADDRESS(#name "_ret") "call *" VECTOR_REG("ax") "\n"       \
    RING_PIECE(name, second, next, check, load) RING_ADDRESS(#name "_" to) "jmp *" VECTOR_REG("ax") "\n"
#define RING(name, begin, end, check, load)                                                                 \
    asm(".text\n" #name ":\n\t" begin load(0) "vmovups (" VECTOR_REG("dx") "), %ymm0\n\txor %ecx, %ecx\n"   \
        #name "_round:\n\tincl " RING_AT(356) "\n\tcmpl $0, " RING_AT(352) "\n\tjne 8f\n\t"                 \
        RING_ADDRESS(#name "_0") "jmp *" VECTOR_REG("ax") "\n"                                              \
        "7:\n\tmovl $1, " RING_AT(360) "\n8:\n\t" end "\n\tvzeroupper\n" #name "_ret:\n\tret\n"             \
        RING_PAIR(name, 0, 1, 2, "2", check, load) RING_PAIR(name, 2, 3, 4, "4", check, load)               \
        RING_PAIR(name, 4, 5, 6, "6", check, load) RING_PAIR(name, 6, 7, 0, "round", check, load)           \
        ".data\n\t.balign 8\n" #name "_pieces:\n\t" RING_POINTER #name "_0, " #name "_1, " #name "_2, "     \
        #name "_3, " #name "_4, " #name "_5, " #name "_6, " #name "_7\n.text\n");                           \
    extern const BYTE name[] asm(#name), name##_round[] asm(#name "_round"), name##_ret[] asm(#name "_ret"); \
    extern const BYTE *const name##_pieces[] asm(#name "_pieces")

RING(ring_x87, "fldz\n\t", "fstp %st(0)", RING_X87_CHECK, RING_X87_LOAD);
RING(ring_mmx, "", "emms", RING_MMX_CHECK, RING_MMX_LOAD);

static DWORD WINAPI ring_thread(void *code)
{
    ULONG_PTR ax, cx;

    asm volatile("call *%[fn]" : "=a"(ax), "=c"(cx) : [fn] "0"(code), "d"(&ring_data) : "memory", "cc", "xmm0", "xmm1");
    return 0;
}

static void ring_suspend(const char *what, const BYTE *code, const BYTE *round, const BYTE *ret,
                         const BYTE *const *pieces, BOOL mmx)
{
    int seen[RING_PIECES + 1] = {0}, missing = RING_PIECES + 1, i, j;
    HANDLE thread;

    ring_data.stop = ring_data.count = ring_data.bad = 0;
    if (!(thread = CreateThread(NULL, 0, ring_thread, (void *)code, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    /* All of it is compiled then */
    while (ring_data.count < 100 && !ring_data.bad) Sleep(1);
    for (i = 0; i < RING_ROUNDS || (missing && i < RING_MAX_ROUNDS); i++)
    {
        CONTEXT __attribute__((aligned(16))) c;
        const BYTE *pc, *st, *xmm;
        long double number;
        LONG count;
        ULONG_PTR n;

        spin(rand() % 64);
        if (SuspendThread(thread) == ~0u) FAIL("SuspendThread: %lu", GetLastError());
        memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_FULL | CONTEXT_FLOATING_POINT;
#ifdef __i386__
        c.ContextFlags |= CONTEXT_EXTENDED_REGISTERS;
        xmm = c.ExtendedRegisters + 160;
#else
        xmm = (const BYTE *)c.FltSave.XmmRegisters;
#endif
        if (!GetThreadContext(thread, &c)) FAIL("GetThreadContext: %lu", GetLastError());
        if (ring_data.bad) FAIL("%s: other values in a piece after %d suspends", what, i);
        pc = (const BYTE *)(ULONG_PTR)CTX_PC(&c);
        n = CTX_CX(&c);
        if (n >= RING_PIECES || (pc != pieces[n] && !(pc == round && !n) && !(pc == ret && n % 2)))
        {
            for (j = 0; j < RING_PIECES && pieces[j] != pc; j++);
            FAIL("%s, suspend %d: address %p, which is piece %d of %d, with the values of piece %d", what, i, pc, j,
                 RING_PIECES, (int)n);
        }
        st = (const BYTE *)&x87_registers(&c)->FloatRegisters[0];
        number = ring_data.st[n];
        if (mmx ? memcmp(st, &ring_data.mm[n], 8) : memcmp(st, &number, 10))
            FAIL("%s, suspend %d, piece %d: %s is %04x %016llx", what, i, (int)n, mmx ? "MM0" : "ST(0)", *(const WORD *)(st + 8),
                 *(const ULONGLONG *)st);
        if (memcmp(xmm, ring_data.ymm[n], 16))
            FAIL("%s, suspend %d, piece %d: XMM0 is %016llx %016llx", what, i, (int)n, *(const ULONGLONG *)(xmm + 8),
                 *(const ULONGLONG *)xmm);
        j = pc == ret ? RING_PIECES : (int)n;
        if (!seen[j]++) missing--;
        count = ring_data.count;
        if (ResumeThread(thread) == ~0u) FAIL("ResumeThread: %lu", GetLastError());
        /* On from there, until the values were through all pieces */
        while (ring_data.count < count + 2 && !ring_data.bad) YieldProcessor();
    }
    ring_data.stop = 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (ring_data.bad) FAIL("%s: other values in a piece after %d suspends", what, i);
    for (j = 0; j <= RING_PIECES; j++)
        if (!seen[j]) FAIL("%s: no suspend of %d stopped at %s %d", what, i, j < RING_PIECES ? "piece" : "the ret, which is", j);
}

static void suspend_entry(void)
{
    int i, j;

    if (!vector_init()) return;
    for (i = 0; i < RING_PIECES; i++)
    {
        for (j = 0; j < 8; j++) ring_data.ymm[i][j] = 0x01010101 * (0x10 * i + j + 1);
        ring_data.mm[i] = 0x0102030405060700ull * (i + 1) + i;
        ring_data.st[i] = 1000 * i + 3;
    }
    ring_suspend("x87", ring_x87, ring_x87_round, ring_x87_ret, ring_x87_pieces, FALSE);
    ring_suspend("MMX", ring_mmx, ring_mmx_round, ring_mmx_ret, ring_mmx_pieces, TRUE);
}

/* An access violation in a mov from a memory offset after an inc: the handler
 * must get the mov's address, not the inc's */
static void fault_rip_moffs(void)
{
    BYTE *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *bad = new_pages(PAGE, PAGE_NOACCESS);
    static const BYTE code[] = {INC_ECX, 0xa1};
    ULONG_PTR ax = 0, cx = 0;

    memcpy(page, code, sizeof(code));
    memcpy(page + sizeof(code), &bad, ADDR_BYTES);
    page[sizeof(code) + ADDR_BYTES] = 0xc3;
    protect(page, PAGE, PAGE_EXECUTE_READ);
    set_code(page, PAGE);
    asm volatile("call *%[fn]" : "+a"(ax), "+c"(cx) : [fn] "r"(page) : "memory", "cc");
    check_fault(AV, page + sizeof(code) - 1, 0, bad);
    if (fault_cx != 1) FAIL("ecx %lu at the fault, wanted 1", (unsigned long)fault_cx);
}

#ifdef __i386__
/* An errno write by 64-bit code on this thread, then a syscall and an access
 * violation in compiled code, which both use FEX's thread state. 64-bit ntdll
 * keeps errno in TlsSlots[16] of the 64-bit TEB (NTDLL_TLS_ERRNO), and its
 * _errno() writes the low 32 bits of the slot. A 32-bit program cannot run
 * that write, so the case makes it itself, at the 64-bit TEB's offset from
 * this one (WowTebOffset), and puts the old value back. FEX's WOW64 module
 * crashed here when it kept its thread state in that slot. x86_64 code runs as
 * ARM64EC, which keeps nothing in the TEB's TlsSlots. */
static void wow64_errno_slot(void)
{
    BYTE *teb = (BYTE *)NtCurrentTeb(), *page = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    BYTE *bad = new_pages(PAGE, PAGE_NOACCESS);
    LONG offset = *(LONG *)(teb + 0xfdc);
    volatile int *err;
    ULONG_PTR ax = 0;
    int old;

    if (!offset) FAIL("no 64-bit TEB");
    err = (volatile int *)(teb + offset + 0x1480 + 16 * 8);
    /* mov eax, [bad]; ret */
    page[0] = 0xa1;
    memcpy(page + 1, &bad, 4);
    page[5] = 0xc3;
    protect(page, PAGE, PAGE_EXECUTE_READ);
    set_code(page, PAGE);
    old = *err;
    *err = ERANGE;
    SwitchToThread();
    asm volatile("call *%[fn]" : "+a"(ax) : [fn] "r"(page) : "memory", "cc");
    *err = old;
    check_fault(AV, page, 0, bad);
}
#endif

/* iret_to(cs): an IRET to iret_back with the code selector cs and the current
 * flags (x86_64: also the current stack). iret_back restores the stack from the
 * frame pointer, so it returns whether the IRET popped its frame or the handler
 * took iret_back from the frame and left the rest on the stack. */
extern void iret_to(ULONG_PTR cs) __asm__("iret_to");
extern const BYTE iret_at[] __asm__("iret_at");
extern const BYTE iret_end[] __asm__("iret_end");
#if defined(__x86_64__)
__asm__(".text\n.globl iret_to\n.p2align 4\niret_to:\n"
        "push %rbp\nmov %rsp, %rbp\n"
        "mov %ss, %eax\npush %rax\npush %rbp\npushfq\npush %rcx\nlea iret_back(%rip), %rax\npush %rax\n"
        ".globl iret_at\niret_at:\niretq\n"
        "iret_back:\nmov %rbp, %rsp\npop %rbp\nret\n"
        ".globl iret_end\niret_end:\n");
#else
__asm__(".text\n.globl iret_to\n.p2align 4\niret_to:\n"
        "push %ebp\nmov %esp, %ebp\n"
        "pushfl\npushl 8(%ebp)\npushl $iret_back\n"
        ".globl iret_at\niret_at:\niretl\n"
        "iret_back:\nmov %ebp, %esp\npop %ebp\nret\n"
        ".globl iret_end\niret_end:\n");
#endif

static ULONG_PTR current_cs(void)
{
    unsigned short cs;

    asm volatile("movw %%cs, %0" : "=r"(cs));
    return cs;
}

/* An IRET to the code selector bad must raise #GP before it pops its frame,
 * which Windows reports as an access violation at an unknown address, with the
 * pc at the IRET. An IRET to the current selector before and after it must
 * return without a fault, and CS must keep its value. */
static void iret_check(ULONG_PTR bad)
{
    ULONG_PTR cs = current_cs();

    set_code((void *)iret_to, iret_end - (const BYTE *)(void *)iret_to);
    iret_to(cs);
    if (faults) FAIL("IRET to the current selector %#lx: fault %#lx", (unsigned long)cs, fault_code);
    iret_to(bad);
    check_fault(AV, iret_at, 0, (void *)~(ULONG_PTR)0);
    faults = 0;
    iret_to(cs);
    if (faults) FAIL("IRET to the current selector %#lx after %#lx: fault %#lx", (unsigned long)cs,
                     (unsigned long)bad, fault_code);
    if (current_cs() != cs)
        FAIL("CS %#lx after the IRET to %#lx, wanted %#lx", (unsigned long)current_cs(), (unsigned long)bad,
             (unsigned long)cs);
}

/* Code selectors past the end of the GDT: index 32, the first past FEX's
 * table, and the last index. FEX took them and jumped to the frame's address
 * with the frame popped. */
static void iret_cs_past_gdt(void)
{
    iret_check(0x103);
    faults = 0;
    iret_check(0xfffb);
}

/* LDT selectors: a Windows process has no LDT, so even index 0 is past its
 * end */
static void iret_cs_no_ldt(void)
{
    iret_check(0x07);
    faults = 0;
    iret_check(0x0f);
}

/* A null selector, a data segment's, an LDT one and ones past the end of the GDT.
 * 0x33 is Windows' 64-bit code segment, to which 32-bit code can branch there.
 * FEX can't switch the mode, so it must fault and not run the 64-bit code as
 * 32-bit code. */
static const WORD far_bad[] = {
    0, 3, 0x2b, 0x07, 0x103, 0xfffb,
#ifdef __i386__
    0x33,
#endif
};

/* A page in reach of the 32-bit offsets of far branches */
static BYTE *new_low_page(void)
{
    BYTE *page = NULL;
    ULONG_PTR address;

    for (address = 0x20000000; !page && address < 0x70000000; address += 0x1000000)
        page = VirtualAlloc((void *)address, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!page) FAIL("VirtualAlloc: %lu", GetLastError());
    set_code(page, PAGE);
    return page;
}

/* A far call or jump at the start of the page and a ret. The far pointer is at
 * page + 0x200, or in the instruction, which only 32-bit code has. Returns the
 * pointer, and the length of the branch. */
static BYTE *put_far_branch(BYTE *page, BOOL call, BOOL direct, unsigned int *length)
{
    BYTE *pointer = direct ? page + 1 : page + 0x200;
    LONG disp = sizeof(void *) == 4 ? (LONG)(ULONG_PTR)pointer : (LONG)(pointer - (page + 6));

    *length = direct ? 7 : 6;
    page[*length] = 0xc3;
    if (direct) page[0] = call ? 0x9a : 0xea;
    else
    {
        page[0] = 0xff;
        page[1] = call ? 0x1d : 0x2d;
        memcpy(page + 2, &disp, 4);
    }
    return pointer;
}

static void put_far_pointer(BYTE *pointer, const BYTE *target, WORD cs)
{
    DWORD offset = (DWORD)(ULONG_PTR)target;

    memcpy(pointer, &offset, 4);
    memcpy(pointer + 4, &cs, 2);
}

/* A far jump takes a 32-bit offset and a code selector, from memory or, only in
 * 32-bit code, from its own bytes. With the current selector it jumps, and CS
 * keeps its value. With a bad one it must raise #GP at the jump, as an IRET
 * does. FEX raised an illegal instruction for each jump that holds its pointer,
 * and took any selector from memory. */
static void far_jump(void)
{
    const WORD cs = current_cs();
    BYTE *page = new_low_page(), *pointer;
    unsigned int i, direct, length;

    put_code(page + 0x100, 7);
    for (direct = 0; direct < (sizeof(void *) == 4 ? 2 : 1); direct++)
    {
        pointer = put_far_branch(page, FALSE, direct, &length);
        for (i = 0; i <= ARRAYSIZE(far_bad); i++)
        {
            DWORD got;

            put_far_pointer(pointer, page + 0x100, cs);
            faults = 0;
            got = run_code(page);
            if (got != 7 || faults || current_cs() != cs)
                FAIL("%s jump to selector %#x: got %lu, %ld faults, code %#lx, CS %#lx", direct ? "direct" : "indirect", cs,
                     got, faults, fault_code, (unsigned long)current_cs());
            if (i == ARRAYSIZE(far_bad)) break;
            put_far_pointer(pointer, page + 0x100, far_bad[i]);
            run_code(page);
            check_fault(AV, page, 0, (void *)~(ULONG_PTR)0);
            if (current_cs() != cs) FAIL("CS %#lx after a jump to %#x", (unsigned long)current_cs(), far_bad[i]);
        }
    }
}

/* Calls the function with its return address at sp */
static DWORD run_code_at(const BYTE *fn, BYTE *sp)
{
    ULONG_PTR ax, stack = (ULONG_PTR)sp + sizeof(void *);

#ifdef __x86_64__
    asm volatile("xchg %%rsp, %[stack]\n\tcall *%[fn]\n\tmov %[stack], %%rsp"
#else
    asm volatile("xchg %%esp, %[stack]\n\tcall *%[fn]\n\tmov %[stack], %%esp"
#endif
                 : "=&a"(ax), [stack] "+S"(stack) : [fn] "D"(fn) : "ecx", "memory", "cc");
    return ax;
}

/* A far call pushes CS and the address behind it, which a far return takes. With
 * a bad selector it must raise #GP before it changes CS or the stack: the handler
 * returns through the address that the stack pointer is at. The same goes for a
 * fault at its second push, which is a guard page here, so that the call runs
 * again. FEX raised an illegal instruction for each call that holds its pointer,
 * which only 32-bit code has, and took any selector from memory. */
static void far_call(void)
{
    /* mov eax, [esp]; retf, and mov eax, [esp + 4]; retf */
    static const BYTE get_pc[] = {0x8b, 0x04, 0x24, 0xcb}, get_cs[] = {0x8b, 0x44, 0x24, 0x04, 0xcb};
    const WORD cs = current_cs();
    BYTE *page = new_low_page(), *stack = new_pages(32 * PAGE, PAGE_READWRITE), *pointer;
    unsigned int i, direct, length;
    DWORD got;

    memcpy(page + 0x100, get_pc, sizeof(get_pc));
    memcpy(page + 0x180, get_cs, sizeof(get_cs));
    for (direct = 0; direct < (sizeof(void *) == 4 ? 2 : 1); direct++)
    {
        const char *name = direct ? "direct" : "indirect";

        pointer = put_far_branch(page, TRUE, direct, &length);
        for (i = 0; i <= ARRAYSIZE(far_bad); i++)
        {
            put_far_pointer(pointer, page + 0x100, cs);
            faults = 0;
            got = run_code(page);
            if (got != (DWORD)(ULONG_PTR)(page + length) || faults)
                FAIL("%s call: %#lx on the stack, wanted %p, %ld faults, code %#lx", name, got, page + length, faults, fault_code);
            put_far_pointer(pointer, page + 0x180, cs);
            got = run_code(page);
            if ((WORD)got != cs || faults || current_cs() != cs)
                FAIL("%s call: %#lx on the stack, wanted %#x, %ld faults, code %#lx, CS %#lx", name, got, cs, faults, fault_code,
                     (unsigned long)current_cs());
            if (i == ARRAYSIZE(far_bad)) break;
            put_far_pointer(pointer, page + 0x180, far_bad[i]);
            run_code(page);
            check_fault(AV, page, 0, (void *)~(ULONG_PTR)0);
            if (current_cs() != cs) FAIL("CS %#lx after a call to %#x", (unsigned long)current_cs(), far_bad[i]);
        }
        /* CS goes to the lowest word of the upper page */
        put_far_pointer(pointer, page + 0x100, cs);
        protect(stack + 23 * PAGE, PAGE, PAGE_READWRITE | PAGE_GUARD);
        guards = 0;
        got = run_code_at(page, stack + 24 * PAGE + 4);
        if (got != (DWORD)(ULONG_PTR)(page + length) || guards != 1 || guard_pc != (ULONG_PTR)page || faults)
            FAIL("%s call with a guard page in the stack: %#lx on the stack, wanted %p, %ld guard exceptions at %p, %ld faults",
                 name, got, page + length, guards, (void *)guard_pc, faults);
    }
}

/* A far return, also one that frees arguments. With a bad selector it must raise
 * #GP with the stack pointer still at its frame, from where the handler takes the
 * target. FEX went on there with any selector and the frame popped. */
static void far_return(void)
{
    /* mov eax, esp; sub eax, ebp; then mov esp, ebp; pop ebp; ret, with REX.W for the mov in 64-bit code */
    static const BYTE target[] = {
        0x89, 0xe0, 0x29, 0xe8,
#ifdef __x86_64__
        0x48,
#endif
        0x89, 0xec, 0x5d, 0xc3,
    };
    const WORD cs = current_cs();
    BYTE *page = new_low_page(), *p, *pointer, *at;
    unsigned int i, args;
    DWORD got, want;

    memcpy(page + 0x100, target, sizeof(target));
    for (args = 0; args <= 2; args += 2)
    {
        /* push ebp; mov ebp, esp; push 17 for each argument; push cs; push target; retf */
        p = page;
        *p++ = 0x55;
#ifdef __x86_64__
        *p++ = 0x48;
#endif
        *p++ = 0x89;
        *p++ = 0xe5;
        for (i = 0; i < args; i++, p += 5) memcpy(p, "\x68\x11\x00\x00\x00", 5);
        pointer = p;
        memcpy(p, "\x68\x00\x00\x00\x00\x68", 6);
        put_far_pointer(p + 6, page + 0x100, 0);
        p += 10;
        at = p;
#ifdef __x86_64__
        *p++ = 0x48;
#endif
        *p++ = args ? 0xca : 0xcb;
        *p++ = args * sizeof(void *);
        *p = 0;
        for (i = 0; i <= ARRAYSIZE(far_bad); i++)
        {
            memcpy(pointer + 1, &cs, 2);
            faults = 0;
            got = run_code(page);
            if (got || faults || current_cs() != cs)
                FAIL("far return with %u arguments: the stack is off by %ld, %ld faults, code %#lx, CS %#lx", args, got, faults,
                     fault_code, (unsigned long)current_cs());
            if (i == ARRAYSIZE(far_bad)) break;
            memcpy(pointer + 1, &far_bad[i], 2);
            got = run_code(page);
            check_fault(AV, at, 0, (void *)~(ULONG_PTR)0);
            want = -(args + 1) * sizeof(void *);
            if (got != want || current_cs() != cs)
                FAIL("far return with %u arguments to %#x: the stack is at %ld, wanted %ld, CS %#lx", args, far_bad[i], got, want,
                     (unsigned long)current_cs());
        }
    }
}

/* x87_callee_saved: one x87 operation per function, between a marker in each
 * callee-saved register (x86_64: also all 128 bits of XMM6 to XMM15) and a
 * store of them, all in one block. FEX's helpers for these must leave the
 * guest's callee-saved registers alone. At full precision each operation calls
 * the F80 helper its name says (load_store, fldt and fstps_m32 the conversions
 * to f64 and f32, fistp_* and fisttp_* the integer ones, fbld and fbstp the BCD
 * ones), except fild_m32, whose conversion is inline and which is a control.
 * At reduced precision only fldt (the m80 conversion), fsin_big (the F64 sine
 * outside its inline range), fbld and fbstp still call a helper; fsincos uses
 * the inline sine and cosine. Every changed register is listed, then the case
 * fails. */
double x87_res __asm__("x87_res");
int x87_int __asm__("x87_int") = 3;
short x87_i16 __asm__("x87_i16");
long long x87_i64 __asm__("x87_i64");
unsigned char x87_bcd[10] __asm__("x87_bcd") = {0x42};
/* 1.0 as an 80-bit value: the significand's integer bit, then exponent 0x3fff */
const unsigned char x87_m80[10] __asm__("x87_m80") = {0, 0, 0, 0, 0, 0, 0, 0x80, 0xff, 0x3f};
/* Past 2^23, where FEX's inline sine in reduced precision gives up */
const double x87_big __asm__("x87_big") = 1e9;

#if defined(__x86_64__)
#define X87_MEM(s) #s "(%rip)"
#define X87_XMM_IN(n, off) "movdqu x87_want+" #off "(%rip), %xmm" #n "\n"
#define X87_XMM_OUT(n, off) "movdqu %xmm" #n ", " #off "(%rax)\n"
#define X87_ENTER \
    "push %rbx\npush %rbp\npush %rsi\npush %rdi\npush %r12\npush %r13\npush %r14\npush %r15\n" \
    "sub $168, %rsp\n" \
    "movdqu %xmm6, 0(%rsp)\nmovdqu %xmm7, 16(%rsp)\nmovdqu %xmm8, 32(%rsp)\nmovdqu %xmm9, 48(%rsp)\n" \
    "movdqu %xmm10, 64(%rsp)\nmovdqu %xmm11, 80(%rsp)\nmovdqu %xmm12, 96(%rsp)\nmovdqu %xmm13, 112(%rsp)\n" \
    "movdqu %xmm14, 128(%rsp)\nmovdqu %xmm15, 144(%rsp)\nmov %rcx, 160(%rsp)\n" \
    "mov x87_want+0(%rip), %rbx\nmov x87_want+8(%rip), %rbp\nmov x87_want+16(%rip), %rsi\n" \
    "mov x87_want+24(%rip), %rdi\nmov x87_want+32(%rip), %r12\nmov x87_want+40(%rip), %r13\n" \
    "mov x87_want+48(%rip), %r14\nmov x87_want+56(%rip), %r15\n" \
    X87_XMM_IN(6, 64) X87_XMM_IN(7, 80) X87_XMM_IN(8, 96) X87_XMM_IN(9, 112) X87_XMM_IN(10, 128) \
    X87_XMM_IN(11, 144) X87_XMM_IN(12, 160) X87_XMM_IN(13, 176) X87_XMM_IN(14, 192) X87_XMM_IN(15, 208)
#define X87_LEAVE \
    "mov 160(%rsp), %rax\n" \
    "mov %rbx, 0(%rax)\nmov %rbp, 8(%rax)\nmov %rsi, 16(%rax)\nmov %rdi, 24(%rax)\n" \
    "mov %r12, 32(%rax)\nmov %r13, 40(%rax)\nmov %r14, 48(%rax)\nmov %r15, 56(%rax)\n" \
    X87_XMM_OUT(6, 64) X87_XMM_OUT(7, 80) X87_XMM_OUT(8, 96) X87_XMM_OUT(9, 112) X87_XMM_OUT(10, 128) \
    X87_XMM_OUT(11, 144) X87_XMM_OUT(12, 160) X87_XMM_OUT(13, 176) X87_XMM_OUT(14, 192) X87_XMM_OUT(15, 208) \
    "movdqu 0(%rsp), %xmm6\nmovdqu 16(%rsp), %xmm7\nmovdqu 32(%rsp), %xmm8\nmovdqu 48(%rsp), %xmm9\n" \
    "movdqu 64(%rsp), %xmm10\nmovdqu 80(%rsp), %xmm11\nmovdqu 96(%rsp), %xmm12\nmovdqu 112(%rsp), %xmm13\n" \
    "movdqu 128(%rsp), %xmm14\nmovdqu 144(%rsp), %xmm15\nadd $168, %rsp\n" \
    "pop %r15\npop %r14\npop %r13\npop %r12\npop %rdi\npop %rsi\npop %rbp\npop %rbx\nret\n"
typedef unsigned long long x87_reg;
#define X87_XMM_NAMES(n) "xmm" #n " low", "xmm" #n " high"
static const char *const x87_reg_names[] = {
    "rbx", "rbp", "rsi", "rdi", "r12", "r13", "r14", "r15",
    X87_XMM_NAMES(6), X87_XMM_NAMES(7), X87_XMM_NAMES(8), X87_XMM_NAMES(9), X87_XMM_NAMES(10),
    X87_XMM_NAMES(11), X87_XMM_NAMES(12), X87_XMM_NAMES(13), X87_XMM_NAMES(14), X87_XMM_NAMES(15),
};
#define X87_XMM_MARKS(n) 0xa0a0a0a0a0a0a000ull + n, 0xb0b0b0b0b0b0b000ull + n
const x87_reg x87_want[] __asm__("x87_want") = {
    0x1111111111111111ull, 0x2222222222222222ull, 0x3333333333333333ull, 0x4444444444444444ull,
    0x5555555555555555ull, 0x6666666666666666ull, 0x7777777777777777ull, 0x8888888888888888ull,
    X87_XMM_MARKS(6), X87_XMM_MARKS(7), X87_XMM_MARKS(8), X87_XMM_MARKS(9), X87_XMM_MARKS(10),
    X87_XMM_MARKS(11), X87_XMM_MARKS(12), X87_XMM_MARKS(13), X87_XMM_MARKS(14), X87_XMM_MARKS(15),
};
#else
#define X87_MEM(s) #s
#define X87_ENTER \
    "push %ebx\npush %ebp\npush %esi\npush %edi\nmov 20(%esp), %eax\npush %eax\n" \
    "mov x87_want+0, %ebx\nmov x87_want+4, %ebp\nmov x87_want+8, %esi\nmov x87_want+12, %edi\n"
#define X87_LEAVE \
    "mov (%esp), %eax\nmov %ebx, 0(%eax)\nmov %ebp, 4(%eax)\nmov %esi, 8(%eax)\nmov %edi, 12(%eax)\n" \
    "pop %eax\npop %edi\npop %esi\npop %ebp\npop %ebx\nret\n"
typedef unsigned int x87_reg;
static const char *const x87_reg_names[] = {"ebx", "ebp", "esi", "edi"};
const x87_reg x87_want[] __asm__("x87_want") = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
#endif

#define X87_REGS (sizeof(x87_want) / sizeof(x87_want[0]))
#define X87_ST "fstpl " X87_MEM(x87_res) "\n"
#define X87_OP(name, body) \
    extern void x87op_##name(x87_reg *out) __asm__("x87op_" #name); \
    __asm__(".text\n.globl x87op_" #name "\n.p2align 4\nx87op_" #name ":\n" X87_ENTER body X87_LEAVE);

X87_OP(load_store, "fld1\n" X87_ST)
X87_OP(fldt, "fldt " X87_MEM(x87_m80) "\n" X87_ST)
X87_OP(fstps_m32, "fld1\nfstps " X87_MEM(x87_res) "\n")
X87_OP(fadd, "fld1\nfld1\nfaddp\n" X87_ST)
X87_OP(fsub, "fld1\nfld1\nfsubp\n" X87_ST)
X87_OP(fmul, "fld1\nfld1\nfmulp\n" X87_ST)
X87_OP(fdiv, "fld1\nfld1\nfdivrp\n" X87_ST)
X87_OP(fsqrt, "fld1\nfsqrt\n" X87_ST)
X87_OP(fcompp, "fld1\nfld1\nfcompp\n")
X87_OP(fsin, "fld1\nfsin\n" X87_ST)
X87_OP(fsin_big, "fldl " X87_MEM(x87_big) "\nfsin\n" X87_ST)
X87_OP(fcos, "fld1\nfcos\n" X87_ST)
X87_OP(fptan, "fld1\nfptan\n" X87_ST X87_ST)
X87_OP(fpatan, "fld1\nfld1\nfpatan\n" X87_ST)
X87_OP(fsincos, "fld1\nfsincos\n" X87_ST X87_ST)
X87_OP(f2xm1, "fld1\nf2xm1\n" X87_ST)
X87_OP(fyl2x, "fld1\nfld1\nfyl2x\n" X87_ST)
X87_OP(fyl2xp1, "fld1\nfldz\nfyl2xp1\n" X87_ST)
X87_OP(fscale, "fld1\nfld1\nfscale\n" X87_ST X87_ST)
X87_OP(fprem, "fld1\nfld1\nfprem\n" X87_ST X87_ST)
X87_OP(fprem1, "fld1\nfld1\nfprem1\n" X87_ST X87_ST)
X87_OP(frndint, "fld1\nfrndint\n" X87_ST)
X87_OP(fxtract, "fld1\nfxtract\n" X87_ST X87_ST)
X87_OP(fbstp, "fld1\nfbstp " X87_MEM(x87_bcd) "\n")
X87_OP(fbld, "fbld " X87_MEM(x87_bcd) "\n" X87_ST)
X87_OP(fistp_m16, "fld1\nfistps " X87_MEM(x87_i16) "\n")
X87_OP(fistp_m32, "fld1\nfistpl " X87_MEM(x87_int) "\n")
X87_OP(fistp_m64, "fld1\nfistpll " X87_MEM(x87_i64) "\n")
X87_OP(fisttp_m16, "fld1\nfisttps " X87_MEM(x87_i16) "\n")
X87_OP(fisttp_m32, "fld1\nfisttpl " X87_MEM(x87_int) "\n")
X87_OP(fisttp_m64, "fld1\nfisttpll " X87_MEM(x87_i64) "\n")
X87_OP(fild_m32, "fildl " X87_MEM(x87_int) "\n" X87_ST)

static void x87_callee_saved(void)
{
#define X87(name) { #name, x87op_##name }
    static const struct
    {
        const char *name;
        void (*run)(x87_reg *);
    } ops[] =
    {
        X87(load_store), X87(fldt), X87(fstps_m32), X87(fadd), X87(fsub), X87(fmul), X87(fdiv), X87(fsqrt),
        X87(fcompp), X87(fsin), X87(fsin_big), X87(fcos), X87(fptan), X87(fpatan), X87(fsincos), X87(f2xm1),
        X87(fyl2x), X87(fyl2xp1), X87(fscale), X87(fprem), X87(fprem1), X87(frndint), X87(fxtract),
        X87(fbstp), X87(fbld), X87(fistp_m16), X87(fistp_m32), X87(fistp_m64), X87(fisttp_m16),
        X87(fisttp_m32), X87(fisttp_m64), X87(fild_m32),
    };
#undef X87
    x87_reg out[X87_REGS];
    char changed[2048] = "";
    size_t i, r, len;

    for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
    {
        memset(out, 0, sizeof(out));
        ops[i].run(out);
        for (r = 0; r < X87_REGS; r++)
        {
            if (out[r] == x87_want[r]) continue;
            len = strlen(changed);
            snprintf(changed + len, sizeof(changed) - len, "%s %s %s=%#llx", len ? "," : "", ops[i].name,
                     x87_reg_names[r], (unsigned long long)out[r]);
        }
    }
    if (changed[0]) FAIL("changed:%s", changed);
}

/* x87_integer_indefinite: FIST, FISTP and FISTTP of each size, with rounding
 * to nearest and towards zero, the m64 stores also from a value of the block
 * before, which FEX's x87 pass converts on its slow path. With invalid
 * operation masked, NaN and values out of range after rounding store the
 * integer indefinite value, the lowest integer of the size. FEX's reduced
 * precision stored 0 for NaN and saturated values instead. */
struct x87_ints
{
    short fist16, fistp16, fisttp16;
    int fist32, fistp32, fisttp32;
    long long fistp64, fisttp64, fistp64_slow, fisttp64_slow;
};

static void __attribute__((noinline)) x87_store_ints(double v, WORD fcw, struct x87_ints *o)
{
    WORD old_fcw;

    asm volatile("fnstcw %[old]\n\tfldcw %[fcw]\n\t"
                 "fldl %[v]\n\tfists %[fist16]\n\tfistl %[fist32]\n\tfistps %[fistp16]\n\t"
                 "fldl %[v]\n\tfistpl %[fistp32]\n\t"
                 "fldl %[v]\n\tfistpll %[fistp64]\n\t"
                 "fldl %[v]\n\tfisttps %[fisttp16]\n\t"
                 "fldl %[v]\n\tfisttpl %[fisttp32]\n\t"
                 "fldl %[v]\n\tfisttpll %[fisttp64]\n\t"
                 "fldl %[v]\n\tjmp 1f\n1:\n\tfistpll %[fistp64_slow]\n\t"
                 "fldl %[v]\n\tjmp 2f\n2:\n\tfisttpll %[fisttp64_slow]\n\t"
                 "fnclex\n\tfldcw %[old]"
                 : [old] "=m"(old_fcw), [fist16] "=m"(o->fist16), [fist32] "=m"(o->fist32),
                   [fistp16] "=m"(o->fistp16), [fistp32] "=m"(o->fistp32), [fistp64] "=m"(o->fistp64),
                   [fisttp16] "=m"(o->fisttp16), [fisttp32] "=m"(o->fisttp32), [fisttp64] "=m"(o->fisttp64),
                   [fistp64_slow] "=m"(o->fistp64_slow), [fisttp64_slow] "=m"(o->fisttp64_slow)
                 : [v] "m"(v), [fcw] "m"(fcw)
                 : "memory");
}

static void x87_integer_indefinite(void)
{
#define I16 ((short)0x8000)
#define I32 ((int)0x80000000)
#define I64 ((long long)0x8000000000000000ull)
    /* The value, rounded to nearest, and towards zero */
    static const struct
    {
        const char *name;
        double v;
        short nearest16, zero16;
        int nearest32, zero32;
        long long nearest64, zero64;
    } values[] =
    {
        {"NaN", __builtin_nan(""), I16, I16, I32, I32, I64, I64},
        {"inf", __builtin_inf(), I16, I16, I32, I32, I64, I64},
        {"-inf", -__builtin_inf(), I16, I16, I32, I32, I64, I64},
        {"40000", 40000.0, I16, I16, 40000, 40000, 40000, 40000},
        {"-40000", -40000.0, I16, I16, -40000, -40000, -40000, -40000},
        {"32767.5", 32767.5, I16, 32767, 32768, 32767, 32768, 32767},
        {"-32768.5", -32768.5, -32768, -32768, -32768, -32768, -32768, -32768},
        {"3e9", 3.0e9, I16, I16, I32, I32, 3000000000ll, 3000000000ll},
        {"-3e9", -3.0e9, I16, I16, I32, I32, -3000000000ll, -3000000000ll},
        {"2147483647.5", 2147483647.5, I16, I16, I32, 2147483647, 2147483648ll, 2147483647ll},
        {"1e19", 1.0e19, I16, I16, I32, I32, I64, I64},
        {"-1e19", -1.0e19, I16, I16, I32, I32, I64, I64},
    };
    char wrong[4096] = "";
    struct x87_ints o;
    WORD fcw, rc_fcw;
    size_t i, len;
    int chop;

    asm volatile("fnstcw %0" : "=m"(fcw));
    for (chop = 0; chop < 2; chop++)
    {
        rc_fcw = (fcw & ~0xc00) | (chop ? 0xc00 : 0);
        for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
        {
            short r16 = chop ? values[i].zero16 : values[i].nearest16;
            int r32 = chop ? values[i].zero32 : values[i].nearest32;
            long long r64 = chop ? values[i].zero64 : values[i].nearest64;

            memset(&o, 0x55, sizeof(o));
            x87_store_ints(values[i].v, rc_fcw, &o);
#define X87_INT(field, want)                                                                                \
    if (o.field != (want))                                                                                  \
    {                                                                                                       \
        len = strlen(wrong);                                                                                \
        snprintf(wrong + len, sizeof(wrong) - len, "%s %s %s %s=%#llx (want %#llx)", len ? "," : "",       \
                 values[i].name, chop ? "towards zero" : "nearest", #field,                                 \
                 (unsigned long long)o.field & (~0ull >> (64 - 8 * sizeof(o.field))),                       \
                 (unsigned long long)(want) & (~0ull >> (64 - 8 * sizeof(o.field))));                       \
    }
            X87_INT(fist16, r16)
            X87_INT(fistp16, r16)
            X87_INT(fisttp16, values[i].zero16)
            X87_INT(fist32, r32)
            X87_INT(fistp32, r32)
            X87_INT(fisttp32, values[i].zero32)
            X87_INT(fistp64, r64)
            X87_INT(fisttp64, values[i].zero64)
            X87_INT(fistp64_slow, r64)
            X87_INT(fisttp64_slow, values[i].zero64)
#undef X87_INT
        }
    }
    if (wrong[0]) FAIL("wrong:%s", wrong);
#undef I16
#undef I32
#undef I64
}

/* ss_selectors: MOV to SS with selectors of Windows' x64 GDT, which WoW64
 * processes have too, on this thread and on new threads one after another, each
 * of which FEX gives a GDT of its own. SS takes only a present, writable data
 * segment of DPL 3 through a selector of RPL 3. On Windows 0x2b (user data) and,
 * in 64-bit code, 0x53 (the data segment of the 32-bit TEB) load. These raise
 * an access violation at an unknown address with SS unchanged: the null
 * selector, 0x23 and 0x33 (user code), 0x13 and 0x1b (the kernel's code and
 * data, DPL 0), 0x43 (the TSS, a system descriptor), 0x28 (user data at RPL 0)
 * and 0x2f (user data's index in the LDT, which Windows does not give a
 * process). In 32-bit code SS takes the base of 0x53, the TEB's address, so the
 * case leaves that load out there.
 *
 * In x86_64 code IRETQ pops SS too, and checks it as a load of SS does: with
 * the same selectors it raises the same access violation at the IRETQ before
 * changing SS or RSP, and with 0x2b it returns. IRET in 32-bit code pops no SS.
 *
 * FEX's ARM64EC frontend once left its GDT uninitialized, so an SS load read
 * heap contents and faulted when they looked like a code segment. Fresh heap
 * memory is zero, so each x86_64 thread then compiles SS_SPRAY blocks of 251
 * bytes, 25 times "mov $-1, %rax" and a ret, each in a page of its own that
 * stays, as FEX can keep the block of one that is freed: with
 * FEX_DISKCACHE=1 FEX copies the code of a block it looks up into a heap buffer
 * of the block's size, which the thread's heap gives back in the size class of
 * the GDT, and the next thread's GDT then got that 0xff without the zeroing. */
#define SS_THREADS 16
#define SS_SPRAY 16
static BYTE *ss_code;

/* Loads SS with sel through ss_code; returns whether that faulted */
static int ss_set(DWORD sel, ULONG_PTR *ax)
{
    LONG before = faults;
    ULONG_PTR cx = sel;

    *ax = 0xbeef;
    asm volatile("call *%[fn]" : "+a"(*ax) : [fn] "r"(ss_code), "c"(cx) : "memory", "cc");
    return faults != before;
}

static void ss_load(DWORD sel, int loads)
{
    ULONG_PTR ax, restore_ax;
    DWORD ss, now;

    asm volatile("mov %%ss, %0" : "=r"(ss));
    faults = 0;
    ss_set(sel, &ax);
    asm volatile("mov %%ss, %0" : "=r"(now));
    if (loads)
    {
        if (faults)
            FAIL("thread %lu: SS load of %#lx raised %#lx, [0]=%p [1]=%p", GetCurrentThreadId(), sel, fault_code,
                 (void *)fault_info0, (void *)fault_info1);
        if ((ax & 0xffff) != sel || (now & 0xffff) != sel)
            FAIL("thread %lu: SS load of %#lx read back as %#lx, then %#lx", GetCurrentThreadId(), sel,
                 (unsigned long)ax, now);
    }
    else
    {
        check_fault(AV, ss_code, 0, (void *)~(ULONG_PTR)0);
        if (ax != 0xbeef || now != ss)
            FAIL("thread %lu: SS load of %#lx faulted with rax %#lx and SS %#lx, wanted 0xbeef and %#lx",
                 GetCurrentThreadId(), sel, (unsigned long)ax, now, ss);
    }
    if (ss_set(ss, &restore_ax))
        FAIL("thread %lu: SS load of the thread's own %#lx raised %#lx", GetCurrentThreadId(), ss, fault_code);
}

#ifdef __x86_64__
/* IRETQ to a pad with an SS of sel, from SS_IRET in ss_code. The pad puts RSP
 * back. A fault returns to the pad too, as the handler takes the frame's RIP
 * slot for a return address, so RSP there is the frame's top plus 8 then. */
#define SS_IRET 0x100
#define SS_IRETQ (SS_IRET + 17)

static void ss_iret(DWORD sel, int loads)
{
    ULONG_PTR ax, cx = sel, entry_sp, restore_ax;
    DWORD ss;

    asm volatile("mov %%ss, %0" : "=r"(ss));
    faults = 0;
    asm volatile("call *%[fn]" : "=&a"(ax), "+c"(cx), "=&d"(entry_sp) : [fn] "r"(ss_code + SS_IRET) : "memory", "cc");
    if (loads)
    {
        if (faults)
            FAIL("thread %lu: IRETQ with SS %#lx raised %#lx, [0]=%p [1]=%p", GetCurrentThreadId(), sel, fault_code,
                 (void *)fault_info0, (void *)fault_info1);
        if ((ax & 0xffff) != sel || cx != entry_sp)
            FAIL("thread %lu: IRETQ with SS %#lx gave SS %#lx and RSP %p, wanted RSP %p", GetCurrentThreadId(), sel,
                 (unsigned long)ax, (void *)cx, (void *)entry_sp);
    }
    else
    {
        check_fault(AV, ss_code + SS_IRETQ, 0, (void *)~(ULONG_PTR)0);
        if ((ax & 0xffff) != ss || cx != entry_sp - 32)
            FAIL("thread %lu: IRETQ with SS %#lx faulted with SS %#lx and RSP %p, wanted %#lx and %p",
                 GetCurrentThreadId(), sel, (unsigned long)ax, (void *)(cx - 8), ss, (void *)(entry_sp - 40));
    }
    if (ss_set(ss, &restore_ax))
        FAIL("thread %lu: SS load of the thread's own %#lx raised %#lx", GetCurrentThreadId(), ss, fault_code);
}
#endif

static DWORD WINAPI ss_thread(void *arg)
{
    static const DWORD faulting[] = { 0x03, 0x23, 0x33, 0x13, 0x1b, 0x43, 0x28, 0x2f };
    size_t k;
#ifdef __x86_64__
    BYTE *p;
    int i, j;
#endif

    ss_load(0x2b, 1);
#ifdef __x86_64__
    ss_load(0x53, 1);
#endif
    for (k = 0; k < sizeof(faulting) / sizeof(faulting[0]); k++) ss_load(faulting[k], 0);
#ifdef __x86_64__
    ss_iret(0x2b, 1);
    for (k = 0; k < sizeof(faulting) / sizeof(faulting[0]); k++) ss_iret(faulting[k], 0);
    for (i = 0; i < SS_SPRAY; i++)
    {
        p = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
        for (j = 0; j < 25; j++)
        {
            p[10 * j] = 0x48;         /* mov $-1, %rax */
            p[10 * j + 1] = 0xb8;
            memset(p + 10 * j + 2, 0xff, 8);
        }
        p[250] = 0xc3;                /* ret */
        ((void (*)(void))p)();
    }
#endif
    return 0;
}

/* GetSystemInfo must report as many processors as its active processor mask
 * has bits: Dyson Sphere Program overflows its stack when they differ
 * (FEX-Emu/FEX#6228). kernelbase returns MaximumProcessors as
 * dwNumberOfProcessors. Wine fills it in with the count of the process, which
 * WINENCPU can limit, and FEX's processor information hook must leave it alone:
 * the core count of its emulated CPUID leaf 1 is that of the session. */
static void processor_count(void)
{
    SYSTEM_INFO info;
    DWORD_PTR mask;
    DWORD bits = 0;

    GetSystemInfo(&info);
    for (mask = info.dwActiveProcessorMask; mask; mask &= mask - 1) bits++;
    printf("wine-build smoke test: %s dwNumberOfProcessors %lu, dwActiveProcessorMask %#llx\n", ARCH,
           info.dwNumberOfProcessors, (unsigned long long)info.dwActiveProcessorMask);
    if (info.dwNumberOfProcessors != bits)
        FAIL("dwNumberOfProcessors %lu, but dwActiveProcessorMask %#llx has %lu bits", info.dwNumberOfProcessors,
             (unsigned long long)info.dwActiveProcessorMask, bits);
}

static volatile LONG heap_threads;

static DWORD WINAPI heap_waiter(void *arg)
{
    InterlockedIncrement(&heap_threads);
    if (arg) WaitForSingleObject(arg, INFINITE);
    for (;;) spin(1000);
}

static SIZE_T resident_memory(void)
{
    PROCESS_MEMORY_COUNTERS counters = {sizeof(counters)};

    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)))
        FAIL("K32GetProcessMemoryInfo: %lu", GetLastError());
    return counters.WorkingSetSize;
}

static void terminate_waiters(int count, HANDLE event)
{
    HANDLE thread;
    int i;

    for (i = 0; i < count; i++)
    {
        LONG before = heap_threads;

        if (!(thread = CreateThread(NULL, 0, heap_waiter, event, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
        while (heap_threads == before) Sleep(1);
        Sleep(1); /* into its wait or its loop */
        if (!TerminateThread(thread, 0) || WaitForSingleObject(thread, 10000)) FAIL("TerminateThread: %lu", GetLastError());
        CloseHandle(thread);
    }
}

/* The memory of FEX's own that threads leave which another thread terminates in
 * a wait or while they compute. The next thread has to get it. */
static void terminated_heaps(void)
{
    HANDLE event = CreateEventA(NULL, TRUE, FALSE, NULL);
    SIZE_T before, after;

    terminate_waiters(HEAP_WARMUP, event);
    terminate_waiters(HEAP_WARMUP, NULL);
    before = resident_memory();
    terminate_waiters(HEAP_THREADS / 2, event);
    terminate_waiters(HEAP_THREADS / 2, NULL);
    after = resident_memory();
    CloseHandle(event);
    printf("wine-build smoke test: %s %d terminated threads left %ld KB\n", ARCH, HEAP_THREADS,
           (long)(after - before) / 1024);
    if (after > before + HEAP_MAX_GROWTH) FAIL("the process grew by %lu KB", (unsigned long)(after - before) / 1024);
}

#define COMPILER_STRIDE 64 /* between the functions on the page of a compiler thread */

static BYTE *compiler_pages;
static volatile LONG compilers_stop, compiler_starts, compiler_calls[COMPILER_THREADS], compiler_errors;

/* Writes new functions into its page and calls them until compilers_stop. No
 * thread uses the values of an earlier one on the page, as FEX kept its blocks. */
static DWORD WINAPI compiler(void *arg)
{
    const int thread = (ULONG_PTR)arg;
    BYTE *page = compiler_pages + thread * PAGE;
    int i, value = InterlockedIncrement(&compiler_starts) << 20;

    while (!compilers_stop)
    {
        for (i = 0; i < PAGE; i += COMPILER_STRIDE) put_code(page + i, ++value);
        for (i = PAGE - COMPILER_STRIDE; i >= 0; i -= COMPILER_STRIDE, value--)
            if (((int (*)(void))(page + i))() != value) InterlockedIncrement(&compiler_errors);
        value += PAGE / COMPILER_STRIDE + 1;
        compiler_calls[thread]++;
    }
    return 0;
}

/* Threads terminated at random moments while their new code keeps FEX
 * allocating. The next thread takes over what they leave while the others go
 * on, and one that got it in the middle of an allocation would hang or crash. */
static void terminated_compilers(void)
{
    HANDLE threads[COMPILER_THREADS] = {0};
    int i, round, waited;

    compiler_pages = new_pages(COMPILER_THREADS * PAGE, PAGE_EXECUTE_READWRITE);
    for (round = 0; round < COMPILER_ROUNDS; round++)
    {
        i = round % COMPILER_THREADS;
        if (threads[i])
        {
            spin_below(20000);
            if (!TerminateThread(threads[i], 0) || WaitForSingleObject(threads[i], 10000))
                FAIL("round %d: TerminateThread: %lu", round, GetLastError());
            CloseHandle(threads[i]);
        }
        compiler_calls[i] = 0;
        if (!(threads[i] = CreateThread(NULL, 0, compiler, (void *)(ULONG_PTR)i, 0, NULL)))
            FAIL("CreateThread: %lu", GetLastError());
        for (waited = 0; !compiler_calls[i]; waited++)
        {
            if (waited > 10000) FAIL("round %d: the new thread hangs", round);
            Sleep(1);
        }
    }
    compilers_stop = 1;
    if (WaitForMultipleObjects(COMPILER_THREADS, threads, TRUE, 10000)) FAIL("the threads do not end");
    for (i = 0; i < COMPILER_THREADS; i++) CloseHandle(threads[i]);
    if (compiler_errors) FAIL("%ld calls returned a wrong value", compiler_errors);
}

static void ss_selectors(void)
{
    static const BYTE code[] =
    {
        0x8e, 0xd1,                   /* mov %ecx, %ss */
        0x8c, 0xd0,                   /* mov %ss, %eax */
        0xc3,                         /* ret */
    };
#ifdef __x86_64__
    static const BYTE iret[] =
    {
        0x48, 0x89, 0xe2,             /* mov %rsp, %rdx */
        0x51,                         /* push %rcx: SS */
        0x52,                         /* push %rdx: RSP */
        0x9c,                         /* pushfq */
        0x8c, 0xc8,                   /* mov %cs, %eax */
        0x50,                         /* push %rax */
        0x48, 0x8d, 0x05, 3, 0, 0, 0, /* lea pad(%rip), %rax */
        0x50,                         /* push %rax */
        0x48, 0xcf,                   /* iretq */
        0x48, 0x89, 0xe1,             /* pad: mov %rsp, %rcx */
        0x48, 0x89, 0xd4,             /* mov %rdx, %rsp */
        0x8c, 0xd0,                   /* mov %ss, %eax */
        0xc3,                         /* ret */
    };
#endif
    HANDLE thread;
    int i;

    ss_code = new_pages(PAGE, PAGE_EXECUTE_READWRITE);
    memcpy(ss_code, code, sizeof(code));
#ifdef __x86_64__
    memcpy(ss_code + SS_IRET, iret, sizeof(iret));
#endif
    protect(ss_code, PAGE, PAGE_EXECUTE_READ);
    set_code(ss_code, PAGE);
    ss_thread(NULL);
    for (i = 0; i < SS_THREADS; i++)
    {
        if (!(thread = CreateThread(NULL, 0, ss_thread, NULL, 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
}

#define SCAN_THREADS 4
#define SCAN_CODE (16 * PAGE)

/* What the scan reads from: the handler steps over a fault there */
extern const BYTE scan_insn[] __asm__("scan_insn");
static volatile LONG scan_faults, scan_stop;
static volatile ULONG_PTR scan_addr;

static LONG CALLBACK scan_handler(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode != AV || CTX_PC(e->ContextRecord) != (ULONG_PTR)scan_insn)
        return EXCEPTION_CONTINUE_SEARCH;
    scan_addr = e->ExceptionRecord->ExceptionInformation[1];
    InterlockedIncrement(&scan_faults);
    CTX_PC(e->ContextRecord) += 2;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void __attribute__((noinline)) scan_read(const volatile BYTE *p)
{
    BYTE value;

    /* mov al, [ecx or rcx] */
    __asm__ volatile(".globl scan_insn\nscan_insn:\n\t.byte 0x8a, 0x01" : "=a"(value) : "c"(p) : "memory");
}

/* Runs new code all the time in a page run of its own, so that FEX's heap grows
 * and shrinks. Every block has new bytes, as FEX takes back one it kept. It
 * allocates nothing. */
static DWORD WINAPI scan_compiler(void *arg)
{
    BYTE *code = arg;
    int value = 0;

    while (!scan_stop)
    {
        BYTE *p = code;
        int i, adds = 100 + value * 977 % 9000, add = 1 + value % 100;

        *p++ = 0xb8; /* mov eax, value */
        memcpy(p, &value, 4);
        p += 4;
        for (i = 0; i < adds; i++)
        {
            *p++ = 0x83; /* add eax, add */
            *p++ = 0xc0;
            *p++ = add;
            if (i % 64 == 63) /* jmp to the next instruction, which ends the block */
            {
                *p++ = 0xeb;
                *p++ = 0x00;
            }
        }
        *p = 0xc3;
        FlushInstructionCache(GetCurrentProcess(), code, SCAN_CODE);
        if (((int (*)(void))(void *)code)() != value + adds * add) return 1;
        value++;
    }
    return 0;
}

/* The child of scan_memory, a new process, so that its only RWX pages are the
 * ones allocated here */
static int scan_child(void)
{
    BYTE *code[SCAN_THREADS];
    HANDLE threads[SCAN_THREADS];
    ULONGLONG end;
    DWORD exit_code;
    int i;

    current = "scan_child";
    AddVectoredExceptionHandler(1, scan_handler);
    for (i = 0; i < SCAN_THREADS; i++)
    {
        code[i] = new_pages(SCAN_CODE, PAGE_EXECUTE_READWRITE);
        if (!(threads[i] = CreateThread(NULL, 0, scan_compiler, code[i], 0, NULL))) FAIL("CreateThread: %lu", GetLastError());
    }
    for (end = GetTickCount64() + 1000; GetTickCount64() < end;)
    {
        MEMORY_BASIC_INFORMATION info;
        BYTE *addr = NULL, *next, *p;

        for (; VirtualQuery(addr, &info, sizeof(info)); addr = next)
        {
            next = (BYTE *)info.BaseAddress + info.RegionSize;
            if (info.BaseAddress != addr || next <= addr) FAIL("query of %p gave %p to %p", addr, info.BaseAddress, next);
            if (info.State != MEM_COMMIT || info.Type != MEM_PRIVATE) continue;
            if (info.Protect == PAGE_EXECUTE_READWRITE && info.RegionSize > PAGE)
            {
                for (i = 0; i < SCAN_THREADS && info.AllocationBase != code[i]; i++) {}
                if (i == SCAN_THREADS) FAIL("RWX memory at %p to %p that nobody allocated", addr, next);
            }
            if (info.Protect != PAGE_READWRITE && info.Protect != PAGE_EXECUTE_READWRITE) continue;
            for (p = addr; p < next; p += PAGE) scan_read(p);
            if (scan_faults) FAIL("read fault at %p in %p to %p", (void *)scan_addr, addr, next);
        }
    }
    scan_stop = 1;
    if (WaitForMultipleObjects(SCAN_THREADS, threads, TRUE, 10000)) FAIL("the threads did not end");
    for (i = 0; i < SCAN_THREADS; i++)
        if (!GetExitCodeThread(threads[i], &exit_code) || exit_code) FAIL("new code gave a wrong result");
    return 0;
}

/* A program that reads all of its committed, private, writable memory, as a DLL
 * of a game does, while its threads only run new code. FEX's own memory must
 * not be in what it finds: FEX takes it back at any time, and the read faults. */
static void scan_memory(void)
{
    run_child("scan_child", NULL);
}

#ifdef __x86_64__
#define BUFFER_MIN (16u << 20)
#define BUFFERS_WANTED 3
/* The blocks of a function of buffer_compiler, their copies and their size */
#define BUFFER_BLOCKS 32
#define BUFFER_COPIES 32
#define BUFFER_BLOCK_SIZE (5 + 2 * BUFFER_COPIES + 2)

/* Fills FEX's code buffers: rep movsb is 2 bytes here and long in host code. FEX
 * doubles the size of a full buffer up to 128 MB, and replaces a full one of
 * that size by a new one. Each page is a function, and each pass writes new
 * bytes into all of its blocks: FEX takes back a block it kept for the old
 * ones, which fills no buffer. The protect before it untraps the pages. */
static DWORD WINAPI buffer_compiler(void *arg)
{
    BYTE *code = arg;
    int i, j, func, pass;

    for (func = 0; func < SCAN_CODE / PAGE; func++)
    {
        BYTE *p = code + func * PAGE;

        *p++ = 0xb8; /* mov eax, func */
        memcpy(p, &func, 4);
        p += 4;
        *p++ = 0x31; /* xor ecx, ecx: the copies copy nothing */
        *p++ = 0xc9;
        for (i = 0; i < BUFFER_BLOCKS; i++, p += BUFFER_BLOCK_SIZE)
        {
            p[0] = 0xba; /* mov edx, pass */
            memset(p + 5, 0xf3, 2 * BUFFER_COPIES); /* rep movsb */
            for (j = 0; j < BUFFER_COPIES; j++) p[6 + 2 * j] = 0xa4;
            p[BUFFER_BLOCK_SIZE - 2] = 0xeb; /* jmp to the next instruction, which ends the block */
            p[BUFFER_BLOCK_SIZE - 1] = 0x00;
        }
        *p = 0xc3;
    }
    for (pass = 0; !scan_stop; pass++)
    {
        protect(code, SCAN_CODE, PAGE_EXECUTE_READWRITE);
        for (func = 0; func < SCAN_CODE / PAGE; func++)
            for (i = 0; i < BUFFER_BLOCKS; i++)
                memcpy(code + func * PAGE + 7 + i * BUFFER_BLOCK_SIZE + 1, &pass, 4);
        for (func = 0; func < SCAN_CODE / PAGE; func++)
            if (((int (*)(void))(void *)(code + func * PAGE))() != func) return 1;
    }
    return 0;
}

/* The child of code_buffer_scan. One thread queries, as more of them would keep
 * FEX from the lock its allocations need too. */
static int buffer_child(void)
{
    struct { void *base; SIZE_T size; } seen[64];
    HANDLE threads[SCAN_THREADS];
    MEMORY_BASIC_INFORMATION info;
    BYTE *addr, *from = NULL, *to = (BYTE *)~(ULONG_PTR)0;
    ULONGLONG start, now;
    DWORD exit_code;
    SIZE_T size;
    int i, buffers = 0, steps = 0;

    current = "buffer_child";
    for (i = 0; i < SCAN_THREADS; i++)
        if (!(threads[i] = CreateThread(NULL, 0, buffer_compiler, new_pages(SCAN_CODE, PAGE_EXECUTE_READWRITE), 0, NULL)))
            FAIL("CreateThread: %lu", GetLastError());
    /* Every second pass goes in steps, as a query can also start in the middle of
     * a buffer: it does when that replaced smaller ones since the last query */
    for (start = now = GetTickCount64(); now - start < 2000 || (buffers < BUFFERS_WANTED && now - start < 8000);
         now = GetTickCount64(), steps = from && !steps)
    {
        for (addr = from; addr < to && VirtualQuery(addr, &info, sizeof(info));
             addr = steps ? addr + 2 * BUFFER_MIN : (BYTE *)info.BaseAddress + info.RegionSize)
        {
            if (info.Type != MEM_PRIVATE || info.AllocationProtect != PAGE_EXECUTE_READWRITE || info.RegionSize < BUFFER_MIN) continue;
            if (info.State == MEM_COMMIT)
                FAIL("a code buffer of FEX, %p + %#lx, allocated at %p", info.BaseAddress, (unsigned long)info.RegionSize,
                     info.AllocationBase);
            size = (BYTE *)info.BaseAddress + info.RegionSize - (BYTE *)info.AllocationBase;
            for (i = 0; i < buffers && (seen[i].base != info.AllocationBase || seen[i].size != size); i++) {}
            if (i < buffers || buffers == ARRAYSIZE(seen)) continue;
            /* The first buffer is from the start of the process. FEX puts the
             * later ones around the second, and only a scan of few regions gets
             * to one before FEX has recorded it. */
            if (!from && info.RegionSize > BUFFER_MIN)
            {
                from = (BYTE *)info.AllocationBase - 32 * BUFFER_MIN;
                to = (BYTE *)info.AllocationBase + 16 * BUFFER_MIN;
            }
            seen[buffers].base = info.AllocationBase;
            seen[buffers++].size = size;
        }
    }
    scan_stop = 1;
    if (WaitForMultipleObjects(SCAN_THREADS, threads, TRUE, 10000)) FAIL("the threads did not end");
    for (i = 0; i < SCAN_THREADS; i++)
        if (!GetExitCodeThread(threads[i], &exit_code) || exit_code) FAIL("new code gave a wrong result");
    if (buffers < BUFFERS_WANTED) FAIL("only %d code buffers of FEX seen, too few to test anything", buffers);
    printf("wine-build smoke test: %s %d code buffers of FEX seen as reserved\n", ARCH, buffers);

    /* Memory of the program with the size of a code buffer is the program's */
    for (size = BUFFER_MIN; size <= 8 * BUFFER_MIN; size *= 2)
    {
        void *own = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);

        if (!own) FAIL("VirtualAlloc of %#lx: %lu", (unsigned long)size, GetLastError());
        if (!VirtualQuery(own, &info, sizeof(info)) || info.State != MEM_COMMIT || info.Protect != PAGE_EXECUTE_READWRITE ||
            info.AllocationBase != own || info.RegionSize != size)
            FAIL("own memory %p + %#lx has state %#lx, protection %#lx, size %#lx", own, (unsigned long)size, info.State,
                 info.Protect, (unsigned long)info.RegionSize);
        VirtualFree(own, 0, MEM_RELEASE);
    }
    return 0;
}

/* A query that comes right after FEX allocated a code buffer must not report the
 * buffer as committed either. Queries of an i686 program do not reach them. */
static void code_buffer_scan(void)
{
    run_child("buffer_child", NULL);
}
#endif

#define CASE(name) { #name, name }
static const struct
{
    const char *name;
    void (*run)(void);
} cases[] =
{
    CASE(invalid_opcode),
    CASE(software_interrupts),
    CASE(split_noaccess),
    CASE(split_decommitted),
    CASE(split_private),
    CASE(overlong),
    CASE(reserved_fall_through),
    CASE(reserved_call),
    CASE(decommit_compiled),
    CASE(recommit_noaccess),
    CASE(decommit_then_noaccess),
    CASE(guard_call),
    CASE(guard_view),
    CASE(guard_fall_through),
    CASE(guard_smc),
    CASE(guard_read_then_call),
    CASE(guard_after_block_smc),
    CASE(guard_rearm),
    CASE(guard_noexec),
    CASE(guard_straddle_rx_rx),
    CASE(guard_straddle_rwx_rx),
    CASE(guard_straddle_rwx_rwx),
    CASE(guard_then_overlong_rx),
    CASE(guard_then_overlong_rwx),
    CASE(callback_depth_retry),
    CASE(trapped_writes),
    CASE(rwx_to_rx_write),
    CASE(rwx_to_rx_write_compiled),
    CASE(rwx_to_rx_write_three_pages),
    CASE(rwx_patch_restore),
    CASE(rwx_query_restore),
    CASE(trapped_alloc_free),
    CASE(trapped_protect),
    CASE(trapped_query),
    CASE(trapped_query_rx_neighbours),
    CASE(trapped_write_self),
    CASE(trapped_write_self_cow),
    CASE(trapped_write_other),
    CASE(cross_process_smc),
    CASE(cross_process_smc_wait),
    CASE(cross_process_smc_threads),
    CASE(cross_process_smc_suspend),
    CASE(cross_process_rx),
    CASE(cross_process_restore),
    CASE(cross_process_restore_twice),
    CASE(trapped_syscall_buffer),
    CASE(trapped_read),
    CASE(trapped_read_poll),
    CASE(trapped_read_poll_other),
    CASE(trapped_read_many),
    CASE(trap_flag_ignored),
    CASE(guard_race),
    CASE(guard_while_running),
    CASE(decommit_race),
    CASE(cross_process_protect),
    CASE(rwx_to_rw_race),
    CASE(rwx_to_rw_store),
    CASE(rwx_to_readonly_write),
    CASE(split_lock),
    CASE(split_lock_neighbour),
    CASE(split_lock_fault),
    CASE(split_lock_fault_exit),
    CASE(split_lock_stack),
    CASE(split_lock_tracked),
    CASE(split_lock_inline_smc),
    CASE(rwx_write_race),
    CASE(cross_process_write_race),
    CASE(rx_to_rwx_race),
    CASE(x87_fault),
    CASE(x87_inline_smc),
    CASE(x87_push_smc),
    CASE(x87_context_read),
    CASE(x87_context_write),
    CASE(x87_context_thread),
    CASE(x87_context_keep),
    CASE(x87_fild_fault),
    CASE(vector_fault),
    CASE(vector_own_faults),
    CASE(inline_smc_rerun),
    CASE(validated_page),
    CASE(validated_page_below),
    CASE(kept_code),
    CASE(kept_guard),
    CASE(kept_guard_rwx),
    CASE(kept_noexec),
    CASE(kept_noaccess),
    CASE(kept_decommit),
    CASE(kept_decommit_guard),
    CASE(kept_free),
    CASE(kept_view),
    CASE(kept_guard_race),
    CASE(kept_noexec_race),
    CASE(kept_noaccess_race),
    CASE(kept_code_threads),
    CASE(many_functions),
    CASE(null_call),
    CASE(link_race),
    CASE(return_changed),
    CASE(far_block),
    CASE(long_ir),
#ifdef __x86_64__
    CASE(ec_target),
#endif
    CASE(kept_cost),
    CASE(alias_view_rx),
    CASE(alias_view_reserve),
    CASE(alias_view_rwx),
    CASE(alias_view_wpm),
    CASE(alias_view_child),
    CASE(alias_view_closed),
    CASE(alias_view_late),
    CASE(alias_view_child_writer),
    CASE(alias_view_child_ended),
    CASE(alias_view_overlap),
    CASE(alias_view_copy_protect),
    CASE(alias_view_no_writer),
    CASE(compile_cost),
    CASE(store_cost),
    CASE(read_cost),
    CASE(inline_smc_depth),
    CASE(suspend_depth),
    CASE(suspend_entry),
    CASE(fault_rip_moffs),
    CASE(iret_cs_past_gdt),
    CASE(iret_cs_no_ldt),
    CASE(far_jump),
    CASE(far_call),
    CASE(far_return),
    CASE(x87_callee_saved),
    CASE(x87_integer_indefinite),
#ifdef __i386__
    CASE(wow64_errno_slot),
#endif
    CASE(ss_selectors),
    CASE(processor_count),
    CASE(terminated_heaps),
    CASE(terminated_compilers),
    CASE(scan_memory),
#ifdef __x86_64__
    CASE(code_buffer_scan),
#endif
    /* Last: after a flush on a view FEX checks no view's code in the process */
    CASE(alias_view_flush),
    CASE(alias_view_flush_scope),
};

static int selected(const char *name, int argc, char **argv)
{
    int i;

    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], name)) return 1;
    return argc == 1;
}

int main(int argc, char **argv)
{
    size_t i;
    int ran = 0;

    if (argc > 1 && (!strcmp(argv[1], "wpm_child") || !strcmp(argv[1], "smc_child") || !strcmp(argv[1], "rx_child")
                     || !strcmp(argv[1], "rw_child") || !strcmp(argv[1], "rw2_child")
                     || !strcmp(argv[1], "denied_child") || !strcmp(argv[1], "section_child")
                     || !strcmp(argv[1], "writer_child") || !strcmp(argv[1], "flood_child")
                     || !strcmp(argv[1], "suspend_child") || !strcmp(argv[1], "sender_child")))
        return other_child(argc, argv);
    setvbuf(stdout, NULL, _IONBF, 0);
    srand(GetTickCount());
    if (argc > 1 && !strcmp(argv[1], "scan_child")) return scan_child();
#ifdef __x86_64__
    if (argc > 1 && !strcmp(argv[1], "buffer_child")) return buffer_child();
#endif
    if (argc == 6 && !strcmp(argv[1], "child")) return child_protect(argv);
    if (argc == 6 && !strcmp(argv[1], "write_child")) return write_child(argv);
    AddVectoredExceptionHandler(1, handler);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        if (!selected(cases[i].name, argc, argv)) continue;
        printf("wine-build smoke test: %s case %s\n", ARCH, cases[i].name);
        current = cases[i].name;
        code_lo = code_hi = 0;
        faults = read_faults = guards = read_guards = guard_wrong = stop = go = done = 0;
        cases[i].run();
        ran++;
    }
    if (!ran) FAIL("no such case");
    printf("wine-build smoke test: %s FEX cases passed\n", ARCH);
    return 0;
}
