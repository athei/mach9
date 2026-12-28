/* The workloads that time an engine, a Wine bundle with its emulator and
 * Direct3D. engine.sh builds the program for x86_64 and i686, and the
 * conformance crate's perf command runs it on two bundles and compares the
 * times. It takes the name of one workload and needs no other file, but for
 * coldstart, which starts coldstart-<arch>.exe beside it:
 *
 *   loader      what the packed loader of a protected game does: decode
 *               code into the writable view of a section, unmap that view,
 *               close the section and run the code from an executable view.
 *               Long functions make up most of it, as a compile whose time
 *               grows faster than the code shows there (compile_cost in
 *               smoke/fex.c). The code is new in every run, since FEX keeps
 *               the translation of code that comes back unchanged.
 *   coldstart   start a large program (coldstart.c) that runs each of its
 *               functions once, and wait for its end.
 *   exceptions  raised exceptions and read faults that a vectored handler
 *               continues from.
 *   syscalls    system calls the unix side answers alone, on the clock, on
 *               the address space and on a file.
 *   server      system calls that ask the wineserver.
 *   threads     start a thread and wait for its end.
 *   integer     sort numbers: compares, branches and memory.
 *   sse         multiply points with a matrix, four floats at a time.
 *   x87         the same multiplication on the x87 stack.
 *   d3d11       draws with a constant buffer update each, into a texture.
 *   d3d12       the same scene on Direct3D 12, x86_64 only.
 *
 * The Direct3D scenes open no window and present nothing, so no display
 * paces them. Their setup, shader and pipeline compiles and a first frame
 * included, is not timed.
 *
 * A workload runs for ROUNDS rounds, or until BUDGET_MS is spent, checks its
 * result and prints "perf: <workload> <ms>", the time of its fastest round.
 * The exit status is 0, or 1 after a line that says what failed. */

#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <xmmintrin.h>
#include <initguid.h>
#include <d3d11.h>
#include <d3d12.h>
#include "../smoke/dxbc.h"

#define ROUNDS 5
/* No round starts after this long, so a run stays short on an engine that is
 * many times slower. */
#define BUDGET_MS 3000.0

#define LONG_FUNCS 32
#define LONG_INSTS 4800 /* fewer than the 5000 FEX compiles at once */
#define SHORT_FUNCS 512
#define SHORT_INSTS 50
#define INST_SIZE 5
#define CODE_SIZE ((LONG_FUNCS * LONG_INSTS + SHORT_FUNCS * SHORT_INSTS) * INST_SIZE)

#define EXCEPTIONS 6000
#define CLOCK_CALLS 100000
#define MEMORY_CALLS 10000
#define READ_CALLS 20000
#define SERVER_CALLS 5000
#define THREADS 500

#define NUMBERS 65536
#define SORTS 24
#define POINTS 4096
/* One more than a multiple of 4: after a multiple the points are back in their
 * places, and a loop that did nothing would look right. */
#define SSE_TURNS 12001
#define X87_TURNS 101

#define WIDTH 1280
#define HEIGHT 720
#define FRAMES 20
#define DRAWS 1000
#define FRAMES_IN_FLIGHT 2
#define COLUMNS 40
#define ROWS (DRAWS / COLUMNS)
#define SLOT 256 /* the alignment of a constant buffer view */

static const char *workload = "none";

static void fail(const char *fmt, ...)
{
    va_list args;

    printf("%s failed: ", workload);
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
    printf("\n");
    fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
}

#define CHECK_HR(call) do { \
        HRESULT hr_ = (call); \
        if (FAILED(hr_)) fail("line %d: %#lx", __LINE__, hr_); \
    } while (0)

static double now_ms(void)
{
    LARGE_INTEGER now, freq;

    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return now.QuadPart * 1e3 / freq.QuadPart;
}

/* Writes a function of <insts> instructions, encoded with <key>, and returns
 * what it returns: mov eax, a value, then add eax with other values, ret. */
static DWORD put_function(BYTE *p, unsigned int insts, BYTE key)
{
    static DWORD value = 1;
    DWORD sum = 0;
    unsigned int i, j;
    BYTE inst[INST_SIZE];

    for (i = 0; i < insts; i++, p += INST_SIZE)
    {
        value = value * 1664525 + 1013904223;
        inst[0] = i ? 0x05 : 0xb8;
        memcpy(inst + 1, &value, 4);
        if (i == insts - 1) memset(inst, 0xc3, sizeof(inst));
        else sum += value;
        for (j = 0; j < sizeof(inst); j++) p[j] = inst[j] ^ key;
    }
    return sum;
}

static double loader(void)
{
    static BYTE packed[CODE_SIZE];
    const BYTE key = 0x5a;
    double start, elapsed;
    HANDLE section;
    BYTE *rw, *rx, *p;
    DWORD sum = 0, want = 0;
    unsigned int i;

    for (i = 0, p = packed; i < LONG_FUNCS; i++, p += LONG_INSTS * INST_SIZE)
        want += put_function(p, LONG_INSTS, key);
    for (i = 0; i < SHORT_FUNCS; i++, p += SHORT_INSTS * INST_SIZE)
        want += put_function(p, SHORT_INSTS, key);

    start = now_ms();
    if (!(section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, CODE_SIZE, NULL)))
        fail("CreateFileMapping: %lu", GetLastError());
    if (!(rw = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, CODE_SIZE)))
        fail("mapping the writable view: %lu", GetLastError());
    for (i = 0; i < CODE_SIZE; i++) rw[i] = packed[i] ^ key;
    if (!(rx = MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, CODE_SIZE)))
        fail("mapping the executable view: %lu", GetLastError());
    UnmapViewOfFile(rw);
    CloseHandle(section);
    for (i = 0, p = rx; i < LONG_FUNCS; i++, p += LONG_INSTS * INST_SIZE) sum += ((DWORD (*)(void))p)();
    for (i = 0; i < SHORT_FUNCS; i++, p += SHORT_INSTS * INST_SIZE) sum += ((DWORD (*)(void))p)();
    UnmapViewOfFile(rx);
    elapsed = now_ms() - start;
    if (sum != want) fail("the code returned %#lx, wanted %#lx", sum, want);
    return elapsed;
}

static double coldstart(void)
{
    char path[MAX_PATH], *name;
    STARTUPINFOA si = {.cb = sizeof(si)};
    PROCESS_INFORMATION pi;
    double start, elapsed;
    DWORD status;

    if (!GetModuleFileNameA(NULL, path, sizeof(path))) fail("GetModuleFileName: %lu", GetLastError());
    name = strrchr(path, '\\') + 1;
#ifdef __x86_64__
    snprintf(name, path + sizeof(path) - name, "coldstart-x86_64.exe");
#else
    snprintf(name, path + sizeof(path) - name, "coldstart-i686.exe");
#endif
    start = now_ms();
    if (!CreateProcessA(path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
        fail("starting %s: %lu", path, GetLastError());
    WaitForSingleObject(pi.hProcess, INFINITE);
    elapsed = now_ms() - start;
    if (!GetExitCodeProcess(pi.hProcess, &status) || status) fail("%s ended with %#lx", path, status);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return elapsed;
}

#define EXCEPTION_PERF 0xe0000437
#define LOAD_SIZE 2
static const BYTE load_code[] = {0x8b, 0x01, 0xc3}; /* mov (%ecx), %eax or mov (%rcx), %eax, LOAD_SIZE bytes; ret */
static BYTE *load;
static DWORD raised, faulted;

static LONG CALLBACK handler(EXCEPTION_POINTERS *e)
{
#ifdef __x86_64__
    DWORD64 *pc = &e->ContextRecord->Rip;
#else
    DWORD *pc = &e->ContextRecord->Eip;
#endif

    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_PERF)
    {
        raised++;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || *pc != (ULONG_PTR)load)
        return EXCEPTION_CONTINUE_SEARCH;
    faulted++;
    *pc += LOAD_SIZE;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static double exceptions(void)
{
    double start, elapsed;
    unsigned int i;

    if (!load)
    {
        AddVectoredExceptionHandler(1, handler);
        if (!(load = VirtualAlloc(NULL, sizeof(load_code), MEM_COMMIT, PAGE_EXECUTE_READWRITE)))
            fail("VirtualAlloc: %lu", GetLastError());
        memcpy(load, load_code, sizeof(load_code));
    }
    raised = faulted = 0;
    start = now_ms();
    for (i = 0; i < EXCEPTIONS; i++)
    {
        RaiseException(EXCEPTION_PERF, 0, 0, NULL);
        ((DWORD (__fastcall *)(const DWORD *))load)(NULL);
    }
    elapsed = now_ms() - start;
    if (raised != EXCEPTIONS || faulted != EXCEPTIONS)
        fail("%lu exceptions and %lu faults handled, wanted %d of each", raised, faulted, EXCEPTIONS);
    return elapsed;
}

static double syscalls(void)
{
    static LONG (WINAPI *query_clock)(LARGE_INTEGER *, LARGE_INTEGER *);
    static HANDLE file;
    static BYTE *page;
    MEMORY_BASIC_INFORMATION info;
    char path[MAX_PATH], buffer[512];
    LARGE_INTEGER clock;
    double start;
    DWORD old, size;
    unsigned int i;

    if (!file)
    {
        query_clock = (void *)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryPerformanceCounter");
        if (!query_clock) fail("no NtQueryPerformanceCounter");
        if (!(page = VirtualAlloc(NULL, 0x1000, MEM_COMMIT, PAGE_READWRITE)))
            fail("VirtualAlloc: %lu", GetLastError());
        GetModuleFileNameA(NULL, path, sizeof(path));
        file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) fail("CreateFile: %lu", GetLastError());
    }
    start = now_ms();
    for (i = 0; i < CLOCK_CALLS; i++)
        if (query_clock(&clock, NULL)) fail("NtQueryPerformanceCounter");
    for (i = 0; i < MEMORY_CALLS; i++)
    {
        if (!VirtualProtect(page, 0x1000, i & 1 ? PAGE_READWRITE : PAGE_READONLY, &old))
            fail("VirtualProtect: %lu", GetLastError());
        if (!VirtualQuery(page, &info, sizeof(info))) fail("VirtualQuery: %lu", GetLastError());
    }
    SetFilePointer(file, 0, NULL, FILE_BEGIN);
    for (i = 0; i < READ_CALLS; i++)
    {
        if (!(i % 16)) SetFilePointer(file, 0, NULL, FILE_BEGIN);
        if (!ReadFile(file, buffer, sizeof(buffer), &size, NULL) || size != sizeof(buffer))
            fail("ReadFile: %lu", GetLastError());
    }
    return now_ms() - start;
}

static double server(void)
{
    double start = now_ms();
    unsigned int i;
    HANDLE event;

    for (i = 0; i < SERVER_CALLS; i++)
    {
        if (!(event = CreateEventA(NULL, TRUE, FALSE, NULL))) fail("CreateEvent: %lu", GetLastError());
        if (!CloseHandle(event)) fail("CloseHandle: %lu", GetLastError());
    }
    return now_ms() - start;
}

static DWORD WINAPI count_thread(void *arg)
{
    InterlockedIncrement(arg);
    return 0;
}

static void sift(DWORD *heap, unsigned int root, unsigned int count)
{
    DWORD value = heap[root];
    unsigned int child;

    while ((child = 2 * root + 1) < count)
    {
        if (child + 1 < count && heap[child + 1] > heap[child]) child++;
        if (heap[child] <= value) break;
        heap[root] = heap[child];
        root = child;
    }
    heap[root] = value;
}

static double integer(void)
{
    static DWORD numbers[NUMBERS];
    double start = now_ms();
    DWORD value = 1, sum = 0;
    unsigned int i, sort;

    for (sort = 0; sort < SORTS; sort++)
    {
        for (i = 0; i < NUMBERS; i++) sum += numbers[i] = value = value * 1664525 + 1013904223;
        for (i = NUMBERS / 2; i--;) sift(numbers, i, NUMBERS);
        for (i = NUMBERS; --i;)
        {
            DWORD largest = numbers[0];

            numbers[0] = numbers[i];
            numbers[i] = largest;
            sift(numbers, 0, i);
        }
        for (i = 0; i < NUMBERS; i++)
        {
            if (i && numbers[i - 1] > numbers[i]) fail("number %u is not in order", i);
            sum -= numbers[i];
        }
    }
    if (sum) fail("the numbers changed by %#lx", sum);
    return now_ms() - start;
}

/* A quarter turn, by columns. Its results are exact in every precision. It is
 * volatile, or the compiler leaves out the products with 0, 1 and -1. */
static const volatile float turn[4][4] = {{0, 1, 0, 0}, {-1, 0, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
static _Alignas(16) float matrix[4][4], points[POINTS][4];

static void put_matrix_and_points(void)
{
    unsigned int i;

    for (i = 0; i < 16; i++) matrix[i / 4][i % 4] = turn[i / 4][i % 4];
    for (i = 0; i < POINTS * 4; i++) points[i / 4][i % 4] = i + 1;
}

static void check_points(void)
{
    unsigned int i;

    for (i = 0; i < POINTS; i++)
    {
        const float *p = points[i], x = i * 4 + 1;

        if (p[0] != -(x + 1) || p[1] != x || p[2] != x + 2 || p[3] != x + 3)
            fail("point %u is at %f %f %f %f", i, p[0], p[1], p[2], p[3]);
    }
}

static double sse(void)
{
    __m128 columns[4], p, sum;
    double start, elapsed;
    unsigned int i, turns;

    put_matrix_and_points();
    for (i = 0; i < 4; i++) columns[i] = _mm_load_ps(matrix[i]);
    start = now_ms();
    for (turns = 0; turns < SSE_TURNS; turns++)
    {
        for (i = 0; i < POINTS; i++)
        {
            p = _mm_load_ps(points[i]);
            sum = _mm_mul_ps(columns[0], _mm_shuffle_ps(p, p, 0x00));
            sum = _mm_add_ps(sum, _mm_mul_ps(columns[1], _mm_shuffle_ps(p, p, 0x55)));
            sum = _mm_add_ps(sum, _mm_mul_ps(columns[2], _mm_shuffle_ps(p, p, 0xaa)));
            sum = _mm_add_ps(sum, _mm_mul_ps(columns[3], _mm_shuffle_ps(p, p, 0xff)));
            _mm_store_ps(points[i], sum);
        }
    }
    elapsed = now_ms() - start;
    check_points();
    return elapsed;
}

static double x87(void)
{
    double start, elapsed;
    unsigned int i, row, turns;

    put_matrix_and_points();
    start = now_ms();
    for (turns = 0; turns < X87_TURNS; turns++)
    {
        for (i = 0; i < POINTS; i++)
        {
            float *p = points[i], result[4];

            /* mingw's long double is the 80-bit type, which only the x87 has. */
            for (row = 0; row < 4; row++)
                result[row] = (long double)matrix[0][row] * p[0] + (long double)matrix[1][row] * p[1]
                    + (long double)matrix[2][row] * p[2] + (long double)matrix[3][row] * p[3];
            memcpy(p, result, sizeof(result));
        }
    }
    elapsed = now_ms() - start;
    check_points();
    return elapsed;
}

static double threads(void)
{
    double start = now_ms(), elapsed;
    LONG count = 0;
    HANDLE thread;
    unsigned int i;

    for (i = 0; i < THREADS; i++)
    {
        if (!(thread = CreateThread(NULL, 0, count_thread, &count, 0, NULL)))
            fail("CreateThread: %lu", GetLastError());
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }
    elapsed = now_ms() - start;
    if (count != THREADS) fail("%ld threads ran, wanted %d", count, THREADS);
    return elapsed;
}

/* The scene: a grid of COLUMNS by ROWS quads, one draw each, whose place and
 * color come from the draw's constants. Every STATE_DRAWS draws it switches
 * between two blend states, which draw the same for an opaque color. */

#define STATE_DRAWS 10

struct constants
{
    float offset[4], color[4];
};

/* One cell of the grid at its place 0, the top left */
static const float quad[4][4] =
{
    {-1.0f, 1.0f, 0.5f, 1.0f},
    {-1.0f + 1.6f / COLUMNS, 1.0f, 0.5f, 1.0f},
    {-1.0f, 1.0f - 1.6f / ROWS, 0.5f, 1.0f},
    {-1.0f + 1.6f / COLUMNS, 1.0f - 1.6f / ROWS, 0.5f, 1.0f},
};
static const WORD quad_indices[] = {0, 1, 2, 2, 1, 3};
static const float black[4] = {0.0f, 0.0f, 0.0f, 1.0f};

static struct constants draw_constants(unsigned int frame, unsigned int draw)
{
    struct constants c =
    {
        {(draw % COLUMNS) * 2.0f / COLUMNS, (draw / COLUMNS) * -2.0f / ROWS, 0.0f, 0.0f},
        {(frame & 1) ? 1.0f : 0.0f, (draw & 1) ? 1.0f : 0.0f, 1.0f, 1.0f},
    };
    return c;
}

/* The pixel at the middle of the last draw's quad, RGBA, after <frame> */
#define CHECK_X ((COLUMNS - 1) * WIDTH / COLUMNS + WIDTH / COLUMNS / 3)
#define CHECK_Y ((ROWS - 1) * HEIGHT / ROWS + HEIGHT / ROWS / 3)
static void check_pixel(const void *data, UINT pitch, unsigned int frame)
{
    DWORD want = 0xffff0000u | ((DRAWS - 1) & 1 ? 0xff00 : 0) | (frame & 1 ? 0xff : 0), got;

    memcpy(&got, (const BYTE *)data + CHECK_Y * pitch + CHECK_X * 4, sizeof(got));
    if (got != want) fail("the last draw's pixel is %#lx, wanted %#lx", got, want);
}

/* POSITION in register 0; SV_POSITION in 0 and COLOR in 1; SV_TARGET in 0 */
static const DWORD position_isgn[] =
{
    0x4e475349, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x00000f0f, 0x49534f50, 0x4e4f4954, 0xababab00,
};
#define COLOR_SIGNATURE(tag, color_mask) \
    tag, 0x0000004c, 0x00000002, 0x00000008, \
    0x00000038, 0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000000f, \
    0x00000044, 0x00000000, 0x00000000, 0x00000003, 0x00000001, color_mask, \
    0x505f5653, 0x5449534f, 0x004e4f49, 0x4f4c4f43, 0xabab0052
static const DWORD color_osgn[] = {COLOR_SIGNATURE(0x4e47534f, 0x0000000f)};
static const DWORD color_isgn[] = {COLOR_SIGNATURE(0x4e475349, 0x00000f0f)};
static const DWORD target_osgn[] =
{
    0x4e47534f, 0x0000002c, 0x00000001, 0x00000008, 0x00000020, 0x00000000, 0x00000000, 0x00000003,
    0x00000000, 0x0000000f, 0x545f5653, 0x45475241, 0xabab0054,
};
/* The second and fourth word are the chunk's size and its length, which
 * put_shader fills in. */
static const DWORD vs_shex[] =
{
    0x58454853, 0, 0x00010050, 0,
    0x0100086a,                                                 /* dcl_globalFlags refactoringAllowed */
    0x04000059, 0x00208e46, 0x00000000, 0x00000002,             /* dcl_constantbuffer cb0[2], immediateIndexed */
    0x0300005f, 0x001010f2, 0x00000000,                         /* dcl_input v0.xyzw */
    0x04000067, 0x001020f2, 0x00000000, 0x00000001,             /* dcl_output_siv o0.xyzw, position */
    0x03000065, 0x001020f2, 0x00000001,                         /* dcl_output o1.xyzw */
    0x08000000, 0x001020f2, 0x00000000, 0x00101e46, 0x00000000, 0x00208e46, 0x00000000, 0x00000000,
                                                                /* add o0, v0, cb0[0] */
    0x06000036, 0x001020f2, 0x00000001, 0x00208e46, 0x00000000, 0x00000001, /* mov o1, cb0[1] */
    0x0100003e,                                                 /* ret */
};
static const DWORD ps_shex[] =
{
    0x58454853, 0, 0x00000050, 0,
    0x0100086a,                                                 /* dcl_globalFlags refactoringAllowed */
    0x03001062, 0x001010f2, 0x00000001,                         /* dcl_input_ps linear v1.xyzw */
    0x03000065, 0x001020f2, 0x00000000,                         /* dcl_output o0.xyzw */
    0x05000036, 0x001020f2, 0x00000000, 0x00101e46, 0x00000001, /* mov o0, v1 */
    0x0100003e,                                                 /* ret */
};

struct shader
{
    DWORD code[128], size;
};

/* Makes the DXBC container of two signatures and a shader chunk. */
static void put_shader(struct shader *shader, const DWORD *isgn, const DWORD *osgn, const DWORD *shex, DWORD shex_size)
{
    const DWORD *chunks[] = {isgn, osgn, shex};
    DWORD sizes[] = {isgn[1] + 8, osgn[1] + 8, shex_size}, *out = shader->code, size = 11 * 4;
    unsigned int i;

    out[0] = 0x43425844; /* DXBC */
    out[5] = 1;
    out[7] = 3;
    for (i = 0; i < 3; i++)
    {
        if (size + sizes[i] > sizeof(shader->code)) fail("a shader is larger than its buffer");
        out[8 + i] = size;
        memcpy((BYTE *)out + size, chunks[i], sizes[i]);
        size += sizes[i];
    }
    out = (DWORD *)((BYTE *)shader->code + size - shex_size);
    out[1] = shex_size - 8;
    out[3] = (shex_size - 8) / 4;
    shader->code[6] = shader->size = size;
    set_dxbc_checksum(shader->code, size);
}

static struct shader vs_code, ps_code;

static void put_shaders(void)
{
    put_shader(&vs_code, position_isgn, color_osgn, vs_shex, sizeof(vs_shex));
    put_shader(&ps_code, color_isgn, target_osgn, ps_shex, sizeof(ps_shex));
}

static void *import(const char *dll, const char *name)
{
    HMODULE module = LoadLibraryA(dll);
    void *proc = module ? (void *)GetProcAddress(module, name) : NULL;

    if (!proc) fail("no %s in %s, error %lu", name, dll, GetLastError());
    return proc;
}

static struct
{
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11Texture2D *target, *staging;
    ID3D11RenderTargetView *rtv;
    ID3D11Buffer *constants;
    ID3D11BlendState *blend[2];
    ID3D11Query *done[FRAMES_IN_FLIGHT];
} d11;

static void d3d11_setup(void)
{
    static const D3D11_INPUT_ELEMENT_DESC element =
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    static const D3D11_QUERY_DESC query = {D3D11_QUERY_EVENT, 0};
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const D3D11_VIEWPORT viewport = {0.0f, 0.0f, WIDTH, HEIGHT, 0.0f, 1.0f};
    const UINT stride = sizeof(quad[0]), offset = 0;
    PFN_D3D11_CREATE_DEVICE create = import("d3d11.dll", "D3D11CreateDevice");
    D3D11_TEXTURE2D_DESC texture = {WIDTH, HEIGHT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_BUFFER_DESC buffer = {sizeof(quad), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA data = {quad, 0, 0};
    D3D11_BLEND_DESC blend = {0};
    ID3D11Buffer *vertices, *indices;
    ID3D11InputLayout *layout;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    unsigned int i;

    put_shaders();
    CHECK_HR(create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, &level, 1, D3D11_SDK_VERSION, &d11.device, NULL,
                    &d11.context));
    CHECK_HR(ID3D11Device_CreateTexture2D(d11.device, &texture, NULL, &d11.target));
    CHECK_HR(ID3D11Device_CreateRenderTargetView(d11.device, (ID3D11Resource *)d11.target, NULL, &d11.rtv));
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK_HR(ID3D11Device_CreateTexture2D(d11.device, &texture, NULL, &d11.staging));
    CHECK_HR(ID3D11Device_CreateBuffer(d11.device, &buffer, &data, &vertices));
    buffer.ByteWidth = sizeof(quad_indices);
    buffer.BindFlags = D3D11_BIND_INDEX_BUFFER;
    data.pSysMem = quad_indices;
    CHECK_HR(ID3D11Device_CreateBuffer(d11.device, &buffer, &data, &indices));
    buffer.ByteWidth = SLOT;
    buffer.Usage = D3D11_USAGE_DYNAMIC;
    buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    CHECK_HR(ID3D11Device_CreateBuffer(d11.device, &buffer, NULL, &d11.constants));
    CHECK_HR(ID3D11Device_CreateVertexShader(d11.device, vs_code.code, vs_code.size, NULL, &vs));
    CHECK_HR(ID3D11Device_CreatePixelShader(d11.device, ps_code.code, ps_code.size, NULL, &ps));
    CHECK_HR(ID3D11Device_CreateInputLayout(d11.device, &element, 1, vs_code.code, vs_code.size, &layout));
    blend.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    blend.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    for (i = 0; i < 2; i++)
    {
        blend.RenderTarget[0].BlendEnable = i;
        CHECK_HR(ID3D11Device_CreateBlendState(d11.device, &blend, &d11.blend[i]));
    }
    for (i = 0; i < FRAMES_IN_FLIGHT; i++)
        CHECK_HR(ID3D11Device_CreateQuery(d11.device, &query, &d11.done[i]));

    ID3D11DeviceContext_IASetPrimitiveTopology(d11.context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_IASetInputLayout(d11.context, layout);
    ID3D11DeviceContext_IASetVertexBuffers(d11.context, 0, 1, &vertices, &stride, &offset);
    ID3D11DeviceContext_IASetIndexBuffer(d11.context, indices, DXGI_FORMAT_R16_UINT, 0);
    ID3D11DeviceContext_VSSetShader(d11.context, vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(d11.context, 0, 1, &d11.constants);
    ID3D11DeviceContext_PSSetShader(d11.context, ps, NULL, 0);
    ID3D11DeviceContext_RSSetViewports(d11.context, 1, &viewport);
    ID3D11DeviceContext_OMSetRenderTargets(d11.context, 1, &d11.rtv, NULL);
}

static void d3d11_wait(unsigned int slot)
{
    HRESULT hr;
    BOOL done;

    while ((hr = ID3D11DeviceContext_GetData(d11.context, (ID3D11Asynchronous *)d11.done[slot], &done, sizeof(done),
                                             0)) == S_FALSE)
        SwitchToThread();
    CHECK_HR(hr);
}

/* Draws <frames> frames, waiting for the frame FRAMES_IN_FLIGHT before each
 * and for all of them at the end. */
static void d3d11_frames(unsigned int frames)
{
    D3D11_MAPPED_SUBRESOURCE map;
    struct constants constants;
    unsigned int frame, draw;

    for (frame = 0; frame < frames; frame++)
    {
        if (frame >= FRAMES_IN_FLIGHT) d3d11_wait(frame % FRAMES_IN_FLIGHT);
        ID3D11DeviceContext_ClearRenderTargetView(d11.context, d11.rtv, black);
        for (draw = 0; draw < DRAWS; draw++)
        {
            if (!(draw % STATE_DRAWS))
                ID3D11DeviceContext_OMSetBlendState(d11.context, d11.blend[draw / STATE_DRAWS % 2], black, ~0u);
            constants = draw_constants(frame, draw);
            CHECK_HR(ID3D11DeviceContext_Map(d11.context, (ID3D11Resource *)d11.constants, 0, D3D11_MAP_WRITE_DISCARD,
                                             0, &map));
            memcpy(map.pData, &constants, sizeof(constants));
            ID3D11DeviceContext_Unmap(d11.context, (ID3D11Resource *)d11.constants, 0);
            ID3D11DeviceContext_DrawIndexed(d11.context, ARRAYSIZE(quad_indices), 0, 0);
        }
        ID3D11DeviceContext_End(d11.context, (ID3D11Asynchronous *)d11.done[frame % FRAMES_IN_FLIGHT]);
        ID3D11DeviceContext_Flush(d11.context);
    }
    for (frame = 0; frame < min(frames, FRAMES_IN_FLIGHT); frame++) d3d11_wait(frame);
}

static double d3d11(void)
{
    D3D11_MAPPED_SUBRESOURCE map;
    double start, elapsed;

    if (!d11.device)
    {
        d3d11_setup();
        d3d11_frames(1);
    }
    start = now_ms();
    d3d11_frames(FRAMES);
    elapsed = now_ms() - start;
    ID3D11DeviceContext_CopyResource(d11.context, (ID3D11Resource *)d11.staging, (ID3D11Resource *)d11.target);
    CHECK_HR(ID3D11DeviceContext_Map(d11.context, (ID3D11Resource *)d11.staging, 0, D3D11_MAP_READ, 0, &map));
    check_pixel(map.pData, map.RowPitch, FRAMES - 1);
    ID3D11DeviceContext_Unmap(d11.context, (ID3D11Resource *)d11.staging, 0);
    return elapsed;
}

#ifdef __x86_64__

#define READBACK_PITCH ((WIDTH * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1))
#define GEOMETRY_SIZE 0x10000

static struct
{
    ID3D12Device *device;
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *allocators[FRAMES_IN_FLIGHT];
    ID3D12GraphicsCommandList *list;
    ID3D12RootSignature *signature;
    ID3D12PipelineState *pipelines[2];
    ID3D12Resource *target, *upload, *readback;
    BYTE *data; /* the upload buffer: the quad, then SLOT bytes per draw of each frame in flight */
    D3D12_CPU_DESCRIPTOR_HANDLE rtv;
    ID3D12Fence *fence;
    HANDLE event;
    UINT64 value; /* the fence value of the last submit */
} d12;

static ID3D12Resource *d3d12_buffer(D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_STATES state)
{
    const D3D12_HEAP_PROPERTIES heap = {type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    const D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, size, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                                      D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    ID3D12Resource *buffer;

    CHECK_HR(ID3D12Device_CreateCommittedResource(d12.device, &heap, D3D12_HEAP_FLAG_NONE, &desc, state, NULL,
                                                  &IID_ID3D12Resource, (void **)&buffer));
    return buffer;
}

static void d3d12_setup(void)
{
    static const D3D12_INPUT_ELEMENT_DESC element =
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    const D3D12_COMMAND_QUEUE_DESC queue = {D3D12_COMMAND_LIST_TYPE_DIRECT, 0, D3D12_COMMAND_QUEUE_FLAG_NONE, 0};
    const D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    const D3D12_HEAP_PROPERTIES memory = {D3D12_HEAP_TYPE_DEFAULT, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                                          D3D12_MEMORY_POOL_UNKNOWN, 0, 0};
    const D3D12_RESOURCE_DESC texture = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, WIDTH, HEIGHT, 1, 1,
                                         DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    PFN_D3D12_CREATE_DEVICE create = import("d3d12.dll", "D3D12CreateDevice");
    PFN_D3D12_SERIALIZE_ROOT_SIGNATURE serialize = import("d3d12.dll", "D3D12SerializeRootSignature");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline = {0};
    D3D12_ROOT_SIGNATURE_DESC signature = {0};
    D3D12_ROOT_PARAMETER parameter = {0};
    D3D12_RENDER_TARGET_BLEND_DESC *blend = &pipeline.BlendState.RenderTarget[0];
    ID3D12DescriptorHeap *rtvs;
    ID3DBlob *blob;
    unsigned int i;

    put_shaders();
    CHECK_HR(create(NULL, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&d12.device));
    CHECK_HR(ID3D12Device_CreateCommandQueue(d12.device, &queue, &IID_ID3D12CommandQueue, (void **)&d12.queue));
    for (i = 0; i < FRAMES_IN_FLIGHT; i++)
        CHECK_HR(ID3D12Device_CreateCommandAllocator(d12.device, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                     &IID_ID3D12CommandAllocator, (void **)&d12.allocators[i]));
    CHECK_HR(ID3D12Device_CreateCommandList(d12.device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d12.allocators[0], NULL,
                                            &IID_ID3D12GraphicsCommandList, (void **)&d12.list));
    CHECK_HR(ID3D12GraphicsCommandList_Close(d12.list));
    CHECK_HR(ID3D12Device_CreateFence(d12.device, 0, D3D12_FENCE_FLAG_NONE, &IID_ID3D12Fence, (void **)&d12.fence));
    d12.event = CreateEventA(NULL, FALSE, FALSE, NULL);

    CHECK_HR(ID3D12Device_CreateCommittedResource(d12.device, &memory, D3D12_HEAP_FLAG_NONE, &texture,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET, NULL, &IID_ID3D12Resource,
                                                  (void **)&d12.target));
    CHECK_HR(ID3D12Device_CreateDescriptorHeap(d12.device, &heap, &IID_ID3D12DescriptorHeap, (void **)&rtvs));
    d12.rtv = ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(rtvs);
    ID3D12Device_CreateRenderTargetView(d12.device, d12.target, NULL, d12.rtv);
    d12.readback = d3d12_buffer(D3D12_HEAP_TYPE_READBACK, READBACK_PITCH * HEIGHT, D3D12_RESOURCE_STATE_COPY_DEST);
    d12.upload = d3d12_buffer(D3D12_HEAP_TYPE_UPLOAD, GEOMETRY_SIZE + FRAMES_IN_FLIGHT * DRAWS * SLOT,
                              D3D12_RESOURCE_STATE_GENERIC_READ);
    CHECK_HR(ID3D12Resource_Map(d12.upload, 0, NULL, (void **)&d12.data));
    memcpy(d12.data, quad, sizeof(quad));
    memcpy(d12.data + sizeof(quad), quad_indices, sizeof(quad_indices));

    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
    signature.NumParameters = 1;
    signature.pParameters = &parameter;
    signature.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    CHECK_HR(serialize(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL));
    CHECK_HR(ID3D12Device_CreateRootSignature(d12.device, 0, ID3D10Blob_GetBufferPointer(blob),
                                              ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature,
                                              (void **)&d12.signature));

    pipeline.pRootSignature = d12.signature;
    pipeline.VS.pShaderBytecode = vs_code.code;
    pipeline.VS.BytecodeLength = vs_code.size;
    pipeline.PS.pShaderBytecode = ps_code.code;
    pipeline.PS.BytecodeLength = ps_code.size;
    pipeline.InputLayout.pInputElementDescs = &element;
    pipeline.InputLayout.NumElements = 1;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.SampleMask = ~0u;
    pipeline.SampleDesc.Count = 1;
    pipeline.NumRenderTargets = 1;
    pipeline.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    blend->SrcBlend = D3D12_BLEND_SRC_ALPHA;
    blend->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    blend->BlendOp = D3D12_BLEND_OP_ADD;
    blend->SrcBlendAlpha = D3D12_BLEND_ONE;
    blend->DestBlendAlpha = D3D12_BLEND_ZERO;
    blend->BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend->LogicOp = D3D12_LOGIC_OP_NOOP;
    blend->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    for (i = 0; i < 2; i++)
    {
        blend->BlendEnable = i;
        CHECK_HR(ID3D12Device_CreateGraphicsPipelineState(d12.device, &pipeline, &IID_ID3D12PipelineState,
                                                          (void **)&d12.pipelines[i]));
    }
}

static void d3d12_wait(UINT64 value)
{
    if (ID3D12Fence_GetCompletedValue(d12.fence) >= value) return;
    CHECK_HR(ID3D12Fence_SetEventOnCompletion(d12.fence, value, d12.event));
    if (WaitForSingleObject(d12.event, 10000)) fail("the GPU did not finish within 10 seconds");
}

static void d3d12_submit(void)
{
    CHECK_HR(ID3D12GraphicsCommandList_Close(d12.list));
    ID3D12CommandQueue_ExecuteCommandLists(d12.queue, 1, (ID3D12CommandList **)&d12.list);
    CHECK_HR(ID3D12CommandQueue_Signal(d12.queue, d12.fence, ++d12.value));
}

static void d3d12_begin(unsigned int slot)
{
    CHECK_HR(ID3D12CommandAllocator_Reset(d12.allocators[slot]));
    CHECK_HR(ID3D12GraphicsCommandList_Reset(d12.list, d12.allocators[slot], NULL));
}

/* As d3d11_frames. No work may be in flight. */
static void d3d12_frames(unsigned int frames)
{
    const D3D12_VIEWPORT viewport = {0.0f, 0.0f, WIDTH, HEIGHT, 0.0f, 1.0f};
    const D3D12_RECT scissor = {0, 0, WIDTH, HEIGHT};
    const D3D12_GPU_VIRTUAL_ADDRESS address = ID3D12Resource_GetGPUVirtualAddress(d12.upload);
    const D3D12_VERTEX_BUFFER_VIEW vertices = {address, sizeof(quad), sizeof(quad[0])};
    const D3D12_INDEX_BUFFER_VIEW indices = {address + sizeof(quad), sizeof(quad_indices), DXGI_FORMAT_R16_UINT};
    struct constants constants;
    unsigned int frame, draw, slot;
    SIZE_T offset;

    for (frame = 0; frame < frames; frame++)
    {
        slot = frame % FRAMES_IN_FLIGHT;
        if (frame >= FRAMES_IN_FLIGHT) d3d12_wait(d12.value + 1 - FRAMES_IN_FLIGHT);
        d3d12_begin(slot);
        ID3D12GraphicsCommandList_SetGraphicsRootSignature(d12.list, d12.signature);
        ID3D12GraphicsCommandList_RSSetViewports(d12.list, 1, &viewport);
        ID3D12GraphicsCommandList_RSSetScissorRects(d12.list, 1, &scissor);
        ID3D12GraphicsCommandList_OMSetRenderTargets(d12.list, 1, &d12.rtv, FALSE, NULL);
        ID3D12GraphicsCommandList_IASetPrimitiveTopology(d12.list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D12GraphicsCommandList_IASetVertexBuffers(d12.list, 0, 1, &vertices);
        ID3D12GraphicsCommandList_IASetIndexBuffer(d12.list, &indices);
        ID3D12GraphicsCommandList_ClearRenderTargetView(d12.list, d12.rtv, black, 0, NULL);
        for (draw = 0; draw < DRAWS; draw++)
        {
            if (!(draw % STATE_DRAWS))
                ID3D12GraphicsCommandList_SetPipelineState(d12.list, d12.pipelines[draw / STATE_DRAWS % 2]);
            constants = draw_constants(frame, draw);
            offset = GEOMETRY_SIZE + (slot * DRAWS + draw) * SLOT;
            memcpy(d12.data + offset, &constants, sizeof(constants));
            ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(d12.list, 0, address + offset);
            ID3D12GraphicsCommandList_DrawIndexedInstanced(d12.list, ARRAYSIZE(quad_indices), 1, 0, 0, 0);
        }
        d3d12_submit();
    }
    d3d12_wait(d12.value);
}

static void d3d12_check(unsigned int frame)
{
    const D3D12_RANGE read = {0, READBACK_PITCH * HEIGHT}, written = {0, 0};
    D3D12_TEXTURE_COPY_LOCATION dst = {0}, src = {0};
    D3D12_RESOURCE_BARRIER barrier = {0};
    void *data;

    d3d12_begin(0);
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = d12.target;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    ID3D12GraphicsCommandList_ResourceBarrier(d12.list, 1, &barrier);
    src.pResource = d12.target;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = d12.readback;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    dst.PlacedFootprint.Footprint.Width = WIDTH;
    dst.PlacedFootprint.Footprint.Height = HEIGHT;
    dst.PlacedFootprint.Footprint.Depth = 1;
    dst.PlacedFootprint.Footprint.RowPitch = READBACK_PITCH;
    ID3D12GraphicsCommandList_CopyTextureRegion(d12.list, &dst, 0, 0, 0, &src, NULL);
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    ID3D12GraphicsCommandList_ResourceBarrier(d12.list, 1, &barrier);
    d3d12_submit();
    d3d12_wait(d12.value);
    CHECK_HR(ID3D12Resource_Map(d12.readback, 0, &read, &data));
    check_pixel(data, READBACK_PITCH, frame);
    ID3D12Resource_Unmap(d12.readback, 0, &written);
}

static double d3d12(void)
{
    double start, elapsed;

    if (!d12.device)
    {
        d3d12_setup();
        d3d12_frames(1);
    }
    start = now_ms();
    d3d12_frames(FRAMES);
    elapsed = now_ms() - start;
    d3d12_check(FRAMES - 1);
    return elapsed;
}

#endif /* __x86_64__ */

#define WORKLOAD(name) {#name, name}
static const struct
{
    const char *name;
    double (*round)(void); /* runs one round and returns its time in ms */
} workloads[] =
{
    WORKLOAD(loader),
    WORKLOAD(coldstart),
    WORKLOAD(exceptions),
    WORKLOAD(syscalls),
    WORKLOAD(server),
    WORKLOAD(threads),
    WORKLOAD(integer),
    WORKLOAD(sse),
    WORKLOAD(x87),
    WORKLOAD(d3d11),
#ifdef __x86_64__
    WORKLOAD(d3d12),
#endif
};

int main(int argc, char **argv)
{
    double begin = now_ms(), best = 1e9, elapsed;
    unsigned int i, round;

    for (i = 0; i < ARRAYSIZE(workloads); i++)
    {
        if (argc != 2 || strcmp(argv[1], workloads[i].name)) continue;
        workload = workloads[i].name;
        for (round = 0; round < ROUNDS && (!round || now_ms() - begin < BUDGET_MS); round++)
            if ((elapsed = workloads[i].round()) < best) best = elapsed;
        printf("perf: %s %.3f\n", workload, best);
        fflush(stdout);
        /* The Direct3D objects are left to the process's end. */
        return 0;
    }
    printf("usage: engine <workload>\n");
    return 1;
}
