/* The program bundle-wine.sh builds for x86_64 and runs under the bundled wine
 * to check how a system call returns to x64 code. NtContinue(), a handler that
 * continues from a fault and an APC end that way. Wine writes a context below
 * the new stack pointer then, for FEX, in the return of the system call; it
 * raised a signal for that before (mach9 #737).
 *
 *   regs     every register but rsp, the flags, and the rounding mode, FTZ and
 *            DAZ of MXCSR, after a handled fault, after NtContinue(), after a
 *            fault in the handler and after one in an APC
 *   suspend  the same in WORKERS threads, while two others suspend them, read
 *            their contexts and set them, unchanged or to run a function first
 *            that continues the old one. The registers have to fit the place
 *            where the thread is, the function has to run once with the
 *            registers and the stack pointer it got, and nothing may write the
 *            stack above that.
 *   kill     threads in a loop of NtContinue(), which another process terminates
 *            at random moments. None may run on. TerminateThread() of the own
 *            process suspends a thread first under FEX, so it never comes in the
 *            middle of the return. Every other context has the address it
 *            continues at in st0 too. That makes Wine take the thread for one
 *            inside a unix call, whose end is left to the return.
 *   stack    NtContinue() to a stack pointer just above a page that can't be
 *            written, in a process each. The wanted results are those of an x64
 *            program on Windows for ARM64 (build 26200): a guard page between
 *            the stack limits is used up and the thread goes on, any other
 *            ends the process with STATUS_ACCESS_VIOLATION. 928 bytes above the
 *            page the context just fits, and the code that reads it faults at
 *            its first push. ntdll can't write the frame of that exception
 *            either (mach9 #723).
 *
 * ntdll puts off the signals that suspend and kill a thread while it prepares
 * the return. Without that, and with 40 us of delay at each step, suspend and
 * kill failed in every run. Without the delay it was about 1 of 5500 redirects
 * and 1 of 2600 kills, so a run here finds such a fault only at times.
 * stack fails in every run without the check for a second fault, as the thread
 * then faults for ever.
 *
 * The cases run in this order, or just those named on the command line. */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <winternl.h>

struct regs
{
    ULONG64 gpr[16];  /* in the order of CONTEXT: rax rcx rdx rbx rsp rbp rsi rdi r8-r15 */
    ULONG64 flags;
    DWORD mxcsr, pad;
    M128A xmm[16];
};

struct round
{
    struct regs in, out, set;
    struct round *nested;
};
C_ASSERT(sizeof(struct regs) == 0x190);

#define CMP_FLAGS 0xcd5  /* CF PF AF ZF SF DF OF */
#define PART 0x4000  /* the part of the stack that changes, a page of the host */

extern void fault_round(struct round *r);
extern void cont_round(struct round *r, CONTEXT *ctx);
extern void stack_jump(CONTEXT *ctx);
extern char body_start[], fault_insn[], regs_set[], body_end[], stack_landing[], landing[];
LONG (WINAPI *p_continue)(CONTEXT *, BOOLEAN);
ULONG64 saved_rsp;

__asm__(
    ".text\n"
    ".macro PROLOGUE\n\t"
    "push %rbx\n\tpush %rbp\n\tpush %rsi\n\tpush %rdi\n\tpush %r12\n\tpush %r13\n\tpush %r14\n\tpush %r15\n\t"
    "sub $0xa8,%rsp\n\t"
    "movaps %xmm6,0x00(%rsp)\n\tmovaps %xmm7,0x10(%rsp)\n\tmovaps %xmm8,0x20(%rsp)\n\tmovaps %xmm9,0x30(%rsp)\n\t"
    "movaps %xmm10,0x40(%rsp)\n\tmovaps %xmm11,0x50(%rsp)\n\tmovaps %xmm12,0x60(%rsp)\n\tmovaps %xmm13,0x70(%rsp)\n\t"
    "movaps %xmm14,0x80(%rsp)\n\tmovaps %xmm15,0x90(%rsp)\n\t"
    "stmxcsr 0xa0(%rsp)\n\t"
    "mov %rcx,%r15\n"
    ".endm\n"

    ".globl fault_round\n"
    "fault_round:\n\t"
    "PROLOGUE\n\t"
    "ldmxcsr 0x88(%r15)\n\t"
    "movups 0x90(%r15),%xmm0\n\tmovups 0xa0(%r15),%xmm1\n\tmovups 0xb0(%r15),%xmm2\n\tmovups 0xc0(%r15),%xmm3\n\t"
    "movups 0xd0(%r15),%xmm4\n\tmovups 0xe0(%r15),%xmm5\n\tmovups 0xf0(%r15),%xmm6\n\tmovups 0x100(%r15),%xmm7\n\t"
    "movups 0x110(%r15),%xmm8\n\tmovups 0x120(%r15),%xmm9\n\tmovups 0x130(%r15),%xmm10\n\tmovups 0x140(%r15),%xmm11\n\t"
    "movups 0x150(%r15),%xmm12\n\tmovups 0x160(%r15),%xmm13\n\tmovups 0x170(%r15),%xmm14\n\tmovups 0x180(%r15),%xmm15\n"
    ".globl body_start\n"
    "body_start:\n\t"
    "pushq 0x80(%r15)\n\tpopfq\n\t"
    "mov 0x00(%r15),%rax\n\tmov 0x08(%r15),%rcx\n\tmov 0x10(%r15),%rdx\n\tmov 0x18(%r15),%rbx\n\t"
    "mov 0x28(%r15),%rbp\n\tmov 0x30(%r15),%rsi\n\tmov 0x38(%r15),%rdi\n\tmov 0x40(%r15),%r8\n\t"
    "mov 0x48(%r15),%r9\n\tmov 0x50(%r15),%r10\n\tmov 0x58(%r15),%r11\n\tmov 0x60(%r15),%r12\n\t"
    "mov 0x68(%r15),%r13\n\tmov 0x70(%r15),%r14\n"
    ".globl fault_insn\n"
    "fault_insn:\n\t"
    "movl 8,%eax\n"            /* the handler moves on to regs_set */
    ".globl regs_set\n"
    "regs_set:\n\t"
    "mov %rax,0x190(%r15)\n\tmov %rcx,0x198(%r15)\n\tmov %rdx,0x1a0(%r15)\n\tmov %rbx,0x1a8(%r15)\n\t"
    "mov %rbp,0x1b8(%r15)\n\tmov %rsi,0x1c0(%r15)\n\tmov %rdi,0x1c8(%r15)\n\tmov %r8,0x1d0(%r15)\n\t"
    "mov %r9,0x1d8(%r15)\n\tmov %r10,0x1e0(%r15)\n\tmov %r11,0x1e8(%r15)\n\tmov %r12,0x1f0(%r15)\n\t"
    "mov %r13,0x1f8(%r15)\n\tmov %r14,0x200(%r15)\n\t"
    "pushfq\n\tpopq 0x210(%r15)\n\tcld\n\t"
    "stmxcsr 0x218(%r15)\n\t"
    "movups %xmm0,0x220(%r15)\n\tmovups %xmm1,0x230(%r15)\n\tmovups %xmm2,0x240(%r15)\n\tmovups %xmm3,0x250(%r15)\n\t"
    "movups %xmm4,0x260(%r15)\n\tmovups %xmm5,0x270(%r15)\n\tmovups %xmm6,0x280(%r15)\n\tmovups %xmm7,0x290(%r15)\n\t"
    "movups %xmm8,0x2a0(%r15)\n\tmovups %xmm9,0x2b0(%r15)\n\tmovups %xmm10,0x2c0(%r15)\n\tmovups %xmm11,0x2d0(%r15)\n\t"
    "movups %xmm12,0x2e0(%r15)\n\tmovups %xmm13,0x2f0(%r15)\n\tmovups %xmm14,0x300(%r15)\n\tmovups %xmm15,0x310(%r15)\n"
    ".globl body_end\n"
    "body_end:\n\t"
    "ldmxcsr 0xa0(%rsp)\n\t"
    "movaps 0x00(%rsp),%xmm6\n\tmovaps 0x10(%rsp),%xmm7\n\tmovaps 0x20(%rsp),%xmm8\n\tmovaps 0x30(%rsp),%xmm9\n\t"
    "movaps 0x40(%rsp),%xmm10\n\tmovaps 0x50(%rsp),%xmm11\n\tmovaps 0x60(%rsp),%xmm12\n\tmovaps 0x70(%rsp),%xmm13\n\t"
    "movaps 0x80(%rsp),%xmm14\n\tmovaps 0x90(%rsp),%xmm15\n\t"
    "add $0xa8,%rsp\n\t"
    "pop %r15\n\tpop %r14\n\tpop %r13\n\tpop %r12\n\tpop %rdi\n\tpop %rsi\n\tpop %rbp\n\tpop %rbx\n\t"
    "ret\n"

    ".globl cont_round\n"
    "cont_round:\n\t"
    "PROLOGUE\n\t"
    "mov %rsp,0x98(%rdx)\n\t"
    "mov %rdx,%rcx\n\t"
    "xor %edx,%edx\n\t"
    "sub $0x20,%rsp\n\t"
    "call *p_continue(%rip)\n\t"
    "int3\n"

    ".globl stack_jump\n"
    "stack_jump:\n\t"
    "push %rbx\n\tpush %rbp\n\tpush %rsi\n\tpush %rdi\n\tpush %r12\n\tpush %r13\n\tpush %r14\n\tpush %r15\n\t"
    "mov %rsp,saved_rsp(%rip)\n\t"
    "sub $0x28,%rsp\n\t"
    "xor %edx,%edx\n\t"
    "call *p_continue(%rip)\n\t"
    "int3\n"
    ".globl stack_landing\n"
    "stack_landing:\n\t"
    "mov saved_rsp(%rip),%rsp\n\t"
    "pop %r15\n\tpop %r14\n\tpop %r13\n\tpop %r12\n\tpop %rdi\n\tpop %rsi\n\tpop %rbp\n\tpop %rbx\n\t"
    "ret\n"

    /* rcx: the worker; keeps what the context of the redirect set */
    ".globl landing\n"
    "landing:\n\t"
    "mov %r12,0x00(%rcx)\n\t"
    "mov %rsp,0x08(%rcx)\n\t"
    "movups %xmm6,0x10(%rcx)\n\t"
    "jmp landed\n");

#define WORKERS 4
#define REG_ROUNDS 4000
/* suspend runs this many ms, and on a busy machine on until each of its parts has come at least once, but no longer than
 * the limit. Then it passes and says what did not come. On an idle Mac it redirects about 400 threads, beside 8 spinning
 * processes, all at background priority, about one in 10 seconds. */
#define SUSPEND_TIME 3000
#define SUSPEND_LIMIT 20000
#define KILL_ROUNDS 200
#define CANARY 0x5ca1ab1e0ddba11ull

struct worker
{
    ULONG64 got_r12, got_rsp;  /* set by landing */
    M128A got_xmm6;
    CONTEXT saved;
    ULONG64 want_r12, want_rsp, canary_start, canary_end;
    volatile LONG landed;
    volatile LONG lock;
    HANDLE thread;
    ULONG64 seed;
    struct round rounds[3];
    volatile LONG64 count;
    volatile LONG asked;  /* the other process was asked to terminate the thread */
    int index;
};

static struct worker workers[WORKERS];
static volatile LONG stop, failures;
static volatile LONG64 faults, conts, apcs, suspends, sets, redirects, in_body;

static void fail(const char *what, ULONG64 got, ULONG64 want)
{
    if (InterlockedIncrement(&failures) <= 20)
    {
        printf("wine-build smoke test: x86_64 emureturn failed: %s: got %#llx want %#llx\n", what, got, want);
        fflush(stdout);
    }
}

static ULONG64 rnd(ULONG64 *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    *seed ^= *seed << 17;
    return *seed;
}

static void fill(struct regs *r, ULONG64 *seed)
{
    int i;

    for (i = 0; i < 16; i++) r->gpr[i] = rnd(seed);
    r->flags = (rnd(seed) & CMP_FLAGS) | 0x202;
    r->mxcsr = 0x1f80 | (rnd(seed) & 0xe040);
    for (i = 0; i < 16; i++) { r->xmm[i].Low = rnd(seed); r->xmm[i].High = rnd(seed); }
}

static void compare(const char *what, const struct regs *got, const struct regs *want)
{
    char name[64];
    int i;

    for (i = 0; i < 15; i++)
        if (i != 4 && got->gpr[i] != want->gpr[i])
        {
            sprintf(name, "%s register %d", what, i);
            fail(name, got->gpr[i], want->gpr[i]);
        }
    if ((got->flags ^ want->flags) & CMP_FLAGS)
    {
        sprintf(name, "%s flags", what);
        fail(name, got->flags & CMP_FLAGS, want->flags & CMP_FLAGS);
    }
    if ((got->mxcsr ^ want->mxcsr) & 0xffc0)
    {
        sprintf(name, "%s mxcsr", what);
        fail(name, got->mxcsr, want->mxcsr);
    }
    for (i = 0; i < 16; i++)
        if (memcmp(&got->xmm[i], &want->xmm[i], 16))
        {
            sprintf(name, "%s xmm%d", what, i);
            fail(name, got->xmm[i].Low, want->xmm[i].Low);
        }
}

static void from_context(struct regs *r, const CONTEXT *ctx)
{
    memcpy(r->gpr, &ctx->Rax, sizeof(r->gpr));
    r->flags = ctx->EFlags;
    r->mxcsr = ctx->MxCsr;
    memcpy(r->xmm, &ctx->Xmm0, sizeof(r->xmm));
}

static void to_context(CONTEXT *ctx, const struct regs *r, struct round *round)
{
    ULONG64 rsp = ctx->Rsp;

    memcpy(&ctx->Rax, r->gpr, sizeof(r->gpr));
    ctx->Rsp = rsp;
    ctx->R15 = (ULONG64)round;
    ctx->EFlags = r->flags;
    ctx->MxCsr = ctx->FltSave.MxCsr = r->mxcsr;
    memcpy(&ctx->Xmm0, r->xmm, sizeof(r->xmm));
    ctx->Rip = (ULONG64)regs_set;
}

static void do_fault(struct round *r)
{
    fault_round(r);
    compare("after a fault:", &r->out, &r->set);
}

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep)
{
    CONTEXT *ctx = ep->ContextRecord;
    struct round *r;
    struct regs regs;

    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || ctx->Rip != (ULONG64)fault_insn)
        return EXCEPTION_CONTINUE_SEARCH;
    r = (struct round *)ctx->R15;
    from_context(&regs, ctx);
    compare("in the handler:", &regs, &r->in);
    if (r->nested) do_fault(r->nested);
    to_context(ctx, &r->set, r);
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void CALLBACK apc(ULONG_PTR arg)
{
    do_fault((struct round *)arg);
    InterlockedIncrement64(&apcs);
}

static void do_cont(struct round *r, BOOL lr_is_pc)
{
    CONTEXT ctx;

    RtlCaptureContext(&ctx);
    to_context(&ctx, &r->set, r);
    /* the mantissa of st0 is lr of the ARM64 context, and lr == pc is Wine's mark of a unix call */
    if (lr_is_pc) ctx.FltSave.FloatRegisters[0].Low = ctx.Rip;
    cont_round(r, &ctx);
    compare("after NtContinue:", &r->out, &r->set);
}

static void one_round(struct worker *w, unsigned int i)
{
    int j;

    for (j = 0; j < 3; j++)
    {
        fill(&w->rounds[j].in, &w->seed);
        fill(&w->rounds[j].set, &w->seed);
        w->rounds[j].nested = NULL;
    }
    if (i % 4 == 1) w->rounds[0].nested = &w->rounds[1];
    if (i % 16 == 3) QueueUserAPC(apc, GetCurrentThread(), (ULONG_PTR)&w->rounds[2]);
    if (i & 1)
    {
        do_fault(&w->rounds[0]);
        InterlockedIncrement64(&faults);
    }
    else
    {
        do_cont(&w->rounds[0], (i >> 1) & 1);
        InterlockedIncrement64(&conts);
    }
    if (i % 16 == 3) SleepEx(0, TRUE);
}

static DWORD CALLBACK worker(void *arg)
{
    struct worker *w = arg;
    unsigned int i;

    for (i = 0; !stop; i++) one_round(w, i);
    return 0;
}

void __attribute__((used)) landed(struct worker *w)
{
    const ULONG64 *p;

    if (w->got_r12 != w->want_r12) fail("redirect r12", w->got_r12, w->want_r12);
    if (w->got_rsp != w->want_rsp) fail("redirect rsp", w->got_rsp, w->want_rsp);
    if (w->got_xmm6.Low != ~w->want_r12) fail("redirect xmm6", w->got_xmm6.Low, ~w->want_r12);
    for (p = (ULONG64 *)w->canary_start; p < (ULONG64 *)w->canary_end; p++)
        if (*p != CANARY)
        {
            fail("redirect: the stack above the new rsp changed", *p, CANARY);
            break;
        }
    InterlockedIncrement(&w->landed);
    p_continue(&w->saved, FALSE);
}

static DWORD CALLBACK suspender(void *arg)
{
    ULONG64 seed = 0x9e3779b97f4a7c15ull * (GetCurrentThreadId() + 1), body, *p;
    struct regs regs;
    CONTEXT ctx;

    while (!stop)
    {
        struct worker *w = &workers[rnd(&seed) % WORKERS];
        struct round *r;
        unsigned int spin = rnd(&seed) % 2000, action = rnd(&seed) % 3, i;

        for (i = 0; i < spin; i++) YieldProcessor();
        if (InterlockedCompareExchange(&w->lock, 1, 0)) continue;
        if (SuspendThread(w->thread) == ~0u) fail("SuspendThread", GetLastError(), 0);
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(w->thread, &ctx)) fail("GetThreadContext", GetLastError(), 0);
        InterlockedIncrement64(&suspends);
        body = ctx.Rip >= (ULONG64)body_start && ctx.Rip < (ULONG64)body_end;
        if (body)
        {
            InterlockedIncrement64(&in_body);
            r = (struct round *)ctx.R15;
            from_context(&regs, &ctx);
            if (r < w->rounds || r >= w->rounds + 3) fail("suspended r15", ctx.R15, (ULONG64)w->rounds);
            else if (ctx.Rip == (ULONG64)fault_insn) compare("suspended before:", &regs, &r->in);
            else if (ctx.Rip == (ULONG64)regs_set) compare("suspended after:", &regs, &r->set);
        }
        if (body && action == 1)
        {
            InterlockedIncrement64(&sets);
            if (!SetThreadContext(w->thread, &ctx)) fail("SetThreadContext", GetLastError(), 0);
        }
        else if (body && action == 2)
        {
            LONG before = w->landed;

            w->saved = ctx;
            w->want_rsp = ((ctx.Rsp - 0x600) & ~15ull) - 8;
            w->want_r12 = rnd(&seed);
            w->canary_start = w->want_rsp + 0x40;
            w->canary_end = (ctx.Rsp - 16) & ~7ull;
            for (p = (ULONG64 *)w->canary_start; p < (ULONG64 *)w->canary_end; p++) *p = CANARY;
            ctx.Rsp = w->want_rsp;
            ctx.Rip = (ULONG64)landing;
            ctx.Rcx = (ULONG64)w;
            ctx.R12 = w->want_r12;
            ctx.Xmm6.Low = ~w->want_r12;
            ctx.EFlags = 0x202;
            ctx.MxCsr = ctx.FltSave.MxCsr = 0x1f80;
            InterlockedIncrement64(&redirects);
            if (!SetThreadContext(w->thread, &ctx)) fail("SetThreadContext", GetLastError(), 0);
            ResumeThread(w->thread);
            for (i = GetTickCount(); w->landed == before && GetTickCount() - i < 15000;) Sleep(1);
            if (w->landed == before) { fail("a redirect was lost", w->index, 0); stop = 1; }
            w->lock = 0;
            continue;
        }
        ResumeThread(w->thread);
        w->lock = 0;
    }
    return 0;
}

static void test_suspend(void)
{
    HANDLE threads[WORKERS + 2];
    DWORD start, time;
    int i;

    for (i = 0; i < WORKERS; i++)
    {
        workers[i].index = i;
        workers[i].seed = 0x2545f4914f6cdd1dull * (i + 1);
        threads[i] = workers[i].thread = CreateThread(NULL, 0, worker, &workers[i], 0, NULL);
    }
    for (i = 0; i < 2; i++) threads[WORKERS + i] = CreateThread(NULL, 0, suspender, NULL, 0, NULL);
    start = GetTickCount();
    while (!stop && ((time = GetTickCount() - start) < SUSPEND_TIME ||
                     ((!redirects || !sets || !apcs) && time < SUSPEND_LIMIT)))
        Sleep(100);
    stop = 1;
    if (WaitForMultipleObjects(WORKERS + 2, threads, TRUE, 30000)) fail("the threads did not end", GetLastError(), 0);
    printf("wine-build smoke test: x86_64 emureturn suspended threads %lld times, %lld in the code that is checked, and "
           "redirected %lld\n", suspends, in_body, redirects);
    if (!suspends) fail("no thread was suspended", 0, 1);
    if (!sets) printf("wine-build smoke test: x86_64 emureturn: no context was set\n");
    if (!redirects) printf("wine-build smoke test: x86_64 emureturn: no thread was redirected\n");
    if (!apcs) printf("wine-build smoke test: x86_64 emureturn: no APC ran\n");
}

/* kill */

struct shared
{
    volatile LONG tid[WORKERS];  /* a thread to terminate, 0 once the other process has done it */
    volatile LONG done;
};

static volatile LONG *killer_slots;

static DWORD CALLBACK looper(void *arg)
{
    struct worker *w = arg;
    unsigned int i;

    for (i = 0;; i++)
    {
        fill(&w->rounds[0].set, &w->seed);
        do_cont(&w->rounds[0], i & 1);
        w->count++;
        /* A thread that missed its end while it returned would end in the next system call. Make none once the other
         * process has terminated it. */
        if (w->asked && !killer_slots[w->index]) for (;;) w->count++;
    }
}

static int killer(const char *name)
{
    HANDLE map = OpenFileMappingA(FILE_MAP_WRITE, FALSE, name);
    struct shared *shared = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(*shared));
    ULONG64 seed = 0x9e3779b97f4a7c15ull;
    DWORD start = GetTickCount();
    unsigned int i, spin;

    if (!shared) return 3;
    while (!shared->done && GetTickCount() - start < 100000)
        for (i = 0; i < WORKERS; i++)
        {
            HANDLE thread;
            LONG tid = shared->tid[i];

            if (!tid) continue;
            for (spin = rnd(&seed) % 3000; spin; spin--) YieldProcessor();
            if (!(thread = OpenThread(THREAD_TERMINATE, FALSE, tid))) return 4;
            if (!TerminateThread(thread, 5)) return 5;
            CloseHandle(thread);
            shared->tid[i] = 0;
        }
    return 0;
}

static BOOL wait_zero(volatile LONG *value)
{
    DWORD start = GetTickCount();

    while (*value && GetTickCount() - start < 5000) Sleep(0);
    return !*value;
}

static void test_kill(void)
{
    PROCESS_INFORMATION pi;
    STARTUPINFOA si = {sizeof(si)};
    char name[64], cmd[MAX_PATH + 100], path[MAX_PATH];
    struct shared *shared;
    HANDLE map;
    DWORD code, start;
    int i, n;

    sprintf(name, "emureturn-%lu", GetCurrentProcessId());
    map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(*shared), name);
    shared = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, sizeof(*shared));
    killer_slots = shared->tid;
    GetModuleFileNameA(NULL, path, sizeof(path));
    sprintf(cmd, "\"%s\" killer %s", path, name);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { fail("CreateProcess", GetLastError(), 0); return; }
    for (n = 0; n < KILL_ROUNDS && !failures; n++)
    {
        LONG64 counts[WORKERS];
        DWORD tid;

        for (i = 0; i < WORKERS; i++)
        {
            workers[i].index = i;
            workers[i].seed = 0x2545f4914f6cdd1dull * (n * WORKERS + i + 1);
            workers[i].count = 0;
            workers[i].asked = 0;
            if (!wait_zero(&shared->tid[i])) { fail("the other process does not answer", i, 0); goto done; }
            workers[i].thread = CreateThread(NULL, 0, looper, &workers[i], 0, &tid);
            for (start = GetTickCount(); !workers[i].count && GetTickCount() - start < 5000;) Sleep(0);
            if (!workers[i].count)
            {
                fail("a new thread did not run", i, 0);
                goto done;
            }
            shared->tid[i] = tid;
            workers[i].asked = 1;
        }
        for (i = 0; i < WORKERS; i++)
            if (WaitForSingleObject(workers[i].thread, 10000)) fail("a terminated thread did not end", i, 0);
        for (i = 0; i < WORKERS; i++) counts[i] = workers[i].count;
        Sleep(1);
        for (i = 0; i < WORKERS; i++)
        {
            if (workers[i].count != counts[i]) fail("a terminated thread runs on", workers[i].count, counts[i]);
            if (!GetExitCodeThread(workers[i].thread, &code) || code != 5) fail("exit code", code, 5);
            CloseHandle(workers[i].thread);
        }
    }
done:
    shared->done = 1;
    if (WaitForSingleObject(pi.hProcess, 10000)) fail("the other process did not end", 0, 0);
    GetExitCodeProcess(pi.hProcess, &code);
    if (code) fail("the other process", code, 0);
}

/* stack */

static int stack_child(const char *name, int above)
{
    const NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    volatile char *p;
    char *page;
    DWORD old;
    CONTEXT ctx;
    BOOL ret;

    /* commit the stack down to well below the page */
    page = (char *)(((ULONG64)&ctx - 0x40000) & ~0xffffull);
    for (p = (char *)&ctx; p > page - 0x20000; p -= 0x1000) *p = 0;
    if (page < (char *)tib->StackLimit) return 91;
    if (!strcmp(name, "guard")) ret = VirtualProtect(page, PART, PAGE_READWRITE | PAGE_GUARD, &old);
    else if (!strcmp(name, "readonly")) ret = VirtualProtect(page, PART, PAGE_READONLY, &old);
    else if (!strcmp(name, "noaccess")) ret = VirtualProtect(page, PART, PAGE_NOACCESS, &old);
    else if (!strcmp(name, "decommitted")) ret = VirtualFree(page, PART, MEM_DECOMMIT);
    else ret = TRUE;
    if (!ret) return 92;

    RtlCaptureContext(&ctx);
    ctx.Rsp = (ULONG64)page + PART + above;
    ctx.Rip = (ULONG64)stack_landing;
    stack_jump(&ctx);
    return 42;
}

static void test_stack(void)
{
    static const struct { const char *name; int above; DWORD want; } cases[] =
    {
        {"writable", 16, 42},
        {"guard", 0x8000, 42}, {"guard", 928, 42}, {"guard", 927, 42}, {"guard", 16, 42},
        {"readonly", 0x8000, 42}, {"readonly", 928, STATUS_ACCESS_VIOLATION},
        {"readonly", 927, STATUS_ACCESS_VIOLATION}, {"readonly", 16, STATUS_ACCESS_VIOLATION},
        {"noaccess", 0x8000, 42}, {"noaccess", 928, STATUS_ACCESS_VIOLATION},
        {"noaccess", 927, STATUS_ACCESS_VIOLATION}, {"noaccess", 16, STATUS_ACCESS_VIOLATION},
        {"decommitted", 0x8000, 42}, {"decommitted", 928, STATUS_ACCESS_VIOLATION},
        {"decommitted", 927, STATUS_ACCESS_VIOLATION}, {"decommitted", 16, STATUS_ACCESS_VIOLATION},
    };
    char cmd[MAX_PATH + 100], path[MAX_PATH], what[64];
    unsigned int i;

    GetModuleFileNameA(NULL, path, sizeof(path));
    for (i = 0; i < ARRAYSIZE(cases); i++)
    {
        PROCESS_INFORMATION pi;
        STARTUPINFOA si = {sizeof(si)};
        DWORD code = 0;

        sprintf(cmd, "\"%s\" stack-child %s %d", path, cases[i].name, cases[i].above);
        if (!CreateProcessA(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        {
            fail("CreateProcess", GetLastError(), 0);
            return;
        }
        if (WaitForSingleObject(pi.hProcess, 5000))
        {
            TerminateProcess(pi.hProcess, 99);  /* it hangs */
            WaitForSingleObject(pi.hProcess, 5000);
        }
        GetExitCodeProcess(pi.hProcess, &code);
        sprintf(what, "stack %s, %d above", cases[i].name, cases[i].above);
        if (code != cases[i].want) fail(what, code, cases[i].want);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
}

static void test_regs(void)
{
    unsigned int i;

    workers[0].seed = 0x2545f4914f6cdd1dull;
    for (i = 0; i < REG_ROUNDS && !failures; i++) one_round(&workers[0], i);
}

static const struct
{
    const char *name;
    void (*run)(void);
} modes[] =
{
    {"regs", test_regs},
    {"suspend", test_suspend},
    {"kill", test_kill},
    {"stack", test_stack},
};

int main(int argc, char **argv)
{
    unsigned int i;
    int arg;

    p_continue = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtContinue");
    if (argc == 3 && !strcmp(argv[1], "killer")) return killer(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "stack-child")) return stack_child(argv[2], atoi(argv[3]));
    setvbuf(stdout, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, handler);
    for (i = 0; i < ARRAYSIZE(modes) && !failures; i++)
    {
        for (arg = 1; arg < argc; arg++) if (!strcmp(argv[arg], modes[i].name)) break;
        if (argc > 1 && arg == argc) continue;
        printf("wine-build smoke test: x86_64 emureturn case %s\n", modes[i].name);
        modes[i].run();
    }
    if (failures) return 1;
    printf("wine-build smoke test: x86_64 emureturn cases passed\n");
    return 0;
}
