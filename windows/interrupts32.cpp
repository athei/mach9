// What Windows does with each INT n of a 32-bit program: the exception, its
// parameters and where it is, or what comes back in EAX and EDX. INT 2Eh was
// the system call of 32-bit Windows. The smoke test's case software_interrupts
// expects these values for INT 2Eh, 80h and 0FFh.
#include "measure.hpp"

#ifndef __i386__
#error "build.sh compiles this one for i686"
#endif

namespace {

// EAX is no system call's number, in case an INT makes one.
constexpr DWORD EAX_BEFORE = 0xffff, EDX_BEFORE = 0x22222222;

// mov eax, EAX_BEFORE; mov edx, EDX_BEFORE; <instruction>; nop...; ret
constexpr BYTE CODE[] = {0xb8, 0xff, 0xff, 0x00, 0x00, 0xba, 0x22, 0x22, 0x22, 0x22, 0x90,
                         0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc3};
constexpr DWORD INSTRUCTION = 10, END = sizeof(CODE) - 1;

BYTE *code;
volatile LONG exceptions;
EXCEPTION_RECORD record;
CONTEXT context;

// Notes the first exception and goes on at the RET.
LONG CALLBACK handler(EXCEPTION_POINTERS *e)
{
    const DWORD at = e->ContextRecord->Eip - reinterpret_cast<DWORD>(code);
    if (at > sizeof(CODE)) return EXCEPTION_CONTINUE_SEARCH;
    if (!exceptions) {
        record = *e->ExceptionRecord;
        context = *e->ContextRecord;
    }
    exceptions = exceptions + 1;
    e->ContextRecord->Eip = reinterpret_cast<DWORD>(code) + END;
    return EXCEPTION_CONTINUE_EXECUTION;
}

std::string format(const char *text, ...)
{
    char buffer[128];
    va_list args;
    va_start(args, text);
    vsnprintf(buffer, sizeof(buffer), text, args);
    va_end(args);
    return buffer;
}

std::string changed(DWORD eax, DWORD edx)
{
    std::string out;
    if (eax != EAX_BEFORE) out += format(", eax %#lx", eax);
    if (edx != EDX_BEFORE) out += format(", edx %#lx", edx);
    return out;
}

// Runs a 2-byte instruction and says what came of it. Addresses count from
// the instruction.
std::string run(BYTE first, BYTE second)
{
    const DWORD start = reinterpret_cast<DWORD>(code) + INSTRUCTION;
    DWORD eax, edx;

    memcpy(code, CODE, sizeof(CODE));
    code[INSTRUCTION] = first;
    code[INSTRUCTION + 1] = second;
    FlushInstructionCache(GetCurrentProcess(), code, sizeof(CODE));
    exceptions = 0;
    asm volatile("call *%2" : "=a"(eax), "=d"(edx) : "r"(code) : "ecx", "memory", "cc");
    if (!exceptions) return "no exception" + changed(eax, edx);

    std::string out = format("%#lx at %+ld, eip %+ld, flags %#lx", record.ExceptionCode,
                             static_cast<long>(reinterpret_cast<DWORD>(record.ExceptionAddress) - start),
                             static_cast<long>(context.Eip - start), record.ExceptionFlags);
    for (DWORD i = 0; i < record.NumberParameters; i++)
        out += format("%s%#lx", i ? ", " : ", parameters ", static_cast<DWORD>(record.ExceptionInformation[i]));
    return out + changed(context.Eax, context.Edx);
}

bool control(const char *name, BYTE first, BYTE second, DWORD wanted)
{
    const std::string result = run(first, second);
    const bool holds = exceptions == 1 && record.ExceptionCode == wanted;
    printf("control %s: %s%s\n", name, result.c_str(), holds ? "" : ", FAILED");
    return holds;
}

} // namespace

int main()
{
    BOOL wow64 = FALSE;

    print_windows();
    IsWow64Process(GetCurrentProcess(), &wow64);
    printf("# %s Windows\n", wow64 ? "64-bit" : "32-bit");
    code = static_cast<BYTE *>(VirtualAlloc(nullptr, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE));
    if (!code || !AddVectoredExceptionHandler(1, handler)) stop("no memory or handler");

    bool holds = control("ud2", 0x0f, 0x0b, EXCEPTION_ILLEGAL_INSTRUCTION);
    holds &= control("int3", 0xcc, 0x90, EXCEPTION_BREAKPOINT);
    holds &= control("hlt", 0xf4, 0x90, EXCEPTION_PRIV_INSTRUCTION);

    // Numbers in a row with the same result share a line.
    std::string last;
    unsigned from = 0;
    for (unsigned number = 0; number <= 0x100; number++) {
        std::string result;
        if (number == 0x29) result = "left out, it ends the process";
        else if (number < 0x100) result = run(0xcd, number);
        // INT 2Ah returned the tick count.
        if (number == 0x2a && !exceptions) result = "no exception";
        if (number && result != last) {
            if (from == number - 1) printf("int %02x: %s\n", from, last.c_str());
            else printf("int %02x to %02x: %s\n", from, number - 1, last.c_str());
            from = number;
        }
        last = result;
    }
    return holds ? CONTROLS_HOLD : CONTROL_FAILED;
}
