/* The program bundle-wine.sh builds for i686, x86_64 and aarch64 and runs
 * under the bundled wine to check ntdll's redirect of Valve's Steam client
 * DLLs to lsteamclient.dll. When ntdll maps a DLL of x86 code, whose mapped
 * header names the machine I386 or AMD64 and, if it is a 64-bit image, whose
 * load config has no CHPE metadata, and whose file name is steamclient.dll,
 * steamclient64.dll, gameoverlayrenderer.dll or gameoverlayrenderer64.dll,
 * in any case, and lsteamclient.dll loads through the DLL search path, it
 * writes a jump to lsteamclient's export of the same name over each named
 * export in the DLL's code, and over its entry point, and does not call its
 * DllMain. A 32-bit steamclient.dll keeps its imports unresolved and its
 * link-time base in the ImageBase of its mapped header, which Steam's own
 * code reads; the 64-bit DLLs get their imports from tier0_s64.dll and
 * vstdlib_s64.dll from ntdll. Valve ships no ARM DLLs. A DLL of such a name
 * with ARM code, an ARM64 image in an aarch64 process or an ARM64EC one,
 * whose header names AMD64, in an x86_64 process, loads as it is; when
 * lsteamclient.dll loads, ntdll also prints an error line.
 *
 * The same source builds the DLLs the program loads:
 *
 *   -DSTEAMCLIENT_FAKE         the fake Valve DLL, steamclient.dll for i686
 *                              and steamclient64.dll for x86_64, ARM64EC
 *                              and aarch64; the x86_64 one imports
 *                              smoke_tier0 from tier0_s64.dll.
 *   -DSTEAMCLIENT_LSTEAMCLIENT a stub lsteamclient.dll, which shares
 *                              smoke_shared and the name smoke_data with
 *                              the fake but not smoke_own.
 *   -DSTEAMCLIENT_TIER0        tier0_s64.dll.
 *
 * The program takes one of three cases on the command line, each run from a
 * directory of its own:
 *
 *   inert     no lsteamclient.dll beside the program: the fake loads as it
 *             is, its DllMain runs and its exports run its own code. On
 *             i686 the fake is linked with a base of 0x30000000 and dynamic
 *             base, so the wineserver gives it another address, and the
 *             ImageBase of its mapped header has to be that address: the
 *             move and the rewrite the redirect case relies on.
 *   redirect  lsteamclient.dll beside the program and no tier0_s64.dll:
 *             the fake loads, smoke_shared returns lsteamclient's value,
 *             neither the fake's DllMain nor, through its entry point,
 *             lsteamclient's runs for it, smoke_own still runs the fake's
 *             code, the data export smoke_data keeps its bytes, a copy of
 *             the fake loaded under its name in capitals is redirected too,
 *             and on i686 the fake, moved off its link-time base, has that
 *             base in its header.
 *   native    aarch64 and x86_64, with a fake of ARM code, ARM64 in the
 *             aarch64 process and ARM64EC in the x86_64 one, and
 *             lsteamclient.dll beside the program: the fake loads as it
 *             is, its DllMain ran and smoke_data keeps its bytes, and
 *             smoke_shared, unless it starts with the x64 jump, returns the
 *             fake's value. The program checks the bytes before it calls
 *             the export, so that on aarch64 a jump written over the fake's
 *             ARM64 code shows as a failure line and not as a crash. The
 *             ARM64EC fake's exports and entry point are x64 thunks outside
 *             .text, where ntdll writes no jump, so a Wine that takes it for
 *             x86 code shows there as the skipped DllMain and the missing
 *             error line. bundle-wine.sh wants ntdll's error line that it
 *             does not redirect ARM code on both.
 *
 * Each failed check prints a line naming it and the program goes on with
 * the next; it exits with 3 after a failed check, else with 0 after its
 * "check ok" line.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define FAKE_VALUE 1001
#define LSTEAMCLIENT_VALUE 2002
#define OWN_VALUE 3000 /* plus 1 once the fake's DllMain ran */
#define DATA_BYTES "fake data intact"

#if defined(STEAMCLIENT_TIER0)

__declspec(dllexport) int smoke_tier0(void)
{
    return 1;
}

#elif defined(STEAMCLIENT_FAKE)

/* Only the x64 fake: a call from ARM64EC code into an x64 DLL is
 * smoke/ecimport.c's subject, not this one's. */
#if defined(__x86_64__) && !defined(__arm64ec__)
#define FAKE_IMPORTS_TIER0
__declspec(dllimport) int smoke_tier0(void);
#endif

static volatile LONG attached;

/* In .data, writable, so that a jump written over it does not fault and
 * shows as changed bytes. */
__declspec(dllexport) char smoke_data[sizeof(DATA_BYTES)] = DATA_BYTES;

/* Aligned to 16 bytes, so that a jump written over one function, of at most
 * 12 bytes, does not reach the next. */
__declspec(dllexport) __attribute__((aligned(16))) int smoke_shared(void)
{
#ifdef FAKE_IMPORTS_TIER0
    return FAKE_VALUE - 1 + smoke_tier0();
#else
    return FAKE_VALUE;
#endif
}

/* Calls no import: the imports of a redirected 32-bit steamclient.dll stay
 * unresolved. */
__declspec(dllexport) __attribute__((aligned(16))) int smoke_own(void)
{
    return OWN_VALUE + attached;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) attached = 1;
    return TRUE;
}

#elif defined(STEAMCLIENT_LSTEAMCLIENT)

static volatile LONG attaches;

__declspec(dllexport) int smoke_shared(void)
{
    return LSTEAMCLIENT_VALUE;
}

/* A function here; the fake's export of the name is data. */
__declspec(dllexport) int smoke_data(void)
{
    return 0;
}

__declspec(dllexport) LONG smoke_attaches(void)
{
    return attaches;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH) attaches++;
    return TRUE;
}

#else

#if defined(__aarch64__)
#define ARCH "aarch64"
#define FAKE_NAME "steamclient64.dll"
#define FAKE_NAME_CAPS "STEAMCLIENT64.DLL"
#elif defined(_WIN64)
#define ARCH "x86_64"
#define FAKE_NAME "steamclient64.dll"
#define FAKE_NAME_CAPS "STEAMCLIENT64.DLL"
#else
#define ARCH "i686"
#define FAKE_NAME "steamclient.dll"
#define FAKE_NAME_CAPS "STEAMCLIENT.DLL"
#endif
#ifdef _WIN64
#define CASES "inert|redirect|native"
#else
#define CASES "inert|redirect"
#endif
#define PREFIX "wine-build smoke test: " ARCH " steamclient "

static const char *case_name;
static char dir[MAX_PATH]; /* the program's directory, with the backslash */
static int failures;

static void fail(const char *check, const char *format, ...)
{
    va_list args;

    printf(PREFIX "%s %s failed: ", case_name, check);
    va_start(args, format);
    vprintf(format, args);
    va_end(args);
    printf("\n");
    failures++;
}

static int call(HMODULE module, const char *check, const char *name)
{
    int (*func)(void) = (void *)GetProcAddress(module, name);

    if (!func)
    {
        fail(check, "no export %s", name);
        return -1;
    }
    return func();
}

static void check_data(HMODULE fake)
{
    const unsigned char *data = (const void *)GetProcAddress(fake, "smoke_data");

    if (!data)
        fail("data", "no export smoke_data");
    else if (memcmp(data, DATA_BYTES, sizeof(DATA_BYTES) - 1))
        fail("data", "smoke_data starts with %02x %02x %02x %02x %02x %02x %02x %02x, not \"%s\"", data[0], data[1],
             data[2], data[3], data[4], data[5], data[6], data[7], DATA_BYTES);
}

#ifndef _WIN64
/* The ImageBase in the header of the DLL file at path, 0 if it cannot be
 * read. */
static ULONG_PTR file_image_base(const char *path)
{
    static char header[4096];
    IMAGE_NT_HEADERS *nt;
    HANDLE file;
    DWORD got = 0;
    LONG offset;

    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    ReadFile(file, header, sizeof(header), &got, NULL);
    CloseHandle(file);
    if (got < sizeof(IMAGE_DOS_HEADER)) return 0;
    offset = ((IMAGE_DOS_HEADER *)header)->e_lfanew;
    if (offset < 0 || offset > got - sizeof(*nt)) return 0;
    nt = (IMAGE_NT_HEADERS *)(header + offset);
    return nt->OptionalHeader.ImageBase;
}

/* The ImageBase in the fake's mapped header has to be the fake's address
 * when it loads as it is, and its link-time base when it is redirected. The
 * fake has dynamic base, so the wineserver gives it another address than
 * that base; at that base neither would show anything. */
static void check_image_base(HMODULE fake, BOOL redirected)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)fake + ((IMAGE_DOS_HEADER *)fake)->e_lfanew);
    unsigned long mapped = nt->OptionalHeader.ImageBase, base;
    char path[MAX_PATH + 32];

    snprintf(path, sizeof(path), "%s%s", dir, FAKE_NAME);
    if (!(base = file_image_base(path)))
        fail("imagebase", "cannot read the ImageBase of %s", path);
    else if ((ULONG_PTR)fake == base)
        fail("imagebase", "%s loaded at its link-time base %#lx", FAKE_NAME, base);
    else if (!redirected && mapped != (ULONG_PTR)fake)
        fail("imagebase", "%s at %p has ImageBase %#lx in its header, not its address", FAKE_NAME, (void *)fake,
             mapped);
    else if (redirected && mapped != base)
        fail("imagebase", "%s at %p has ImageBase %#lx in its header, not the link-time base %#lx", FAKE_NAME,
             (void *)fake, mapped, base);
}
#endif

static void inert(void)
{
    HMODULE fake = LoadLibraryA(FAKE_NAME);
    int value;

    if (!fake)
    {
        fail("load", "%s did not load, error %lu", FAKE_NAME, GetLastError());
        return;
    }
    if ((value = call(fake, "value", "smoke_shared")) != FAKE_VALUE)
        fail("value", "smoke_shared returned %d, not the fake's %d", value, FAKE_VALUE);
    if ((value = call(fake, "dllmain", "smoke_own")) != OWN_VALUE + 1)
        fail("dllmain", "smoke_own returned %d, not %d: the fake's DllMain did not run", value, OWN_VALUE + 1);
    check_data(fake);
#ifndef _WIN64
    check_image_base(fake, FALSE);
#endif
}

static void redirect(void)
{
    char path[MAX_PATH + 32], copy_path[MAX_PATH + 32];
    HMODULE fake, lsteamclient, copy;
    int value;

    snprintf(path, sizeof(path), "%s%s", dir, FAKE_NAME);
    if (!(fake = LoadLibraryA(FAKE_NAME)))
    {
        fail("load", "%s did not load, error %lu", FAKE_NAME, GetLastError());
        return;
    }
    if ((value = call(fake, "value", "smoke_shared")) != LSTEAMCLIENT_VALUE)
        fail("value", "smoke_shared returned %d, not lsteamclient's %d (the fake's is %d)", value,
             LSTEAMCLIENT_VALUE, FAKE_VALUE);

    value = call(fake, "own", "smoke_own");
    if (value != OWN_VALUE && value != OWN_VALUE + 1)
        fail("own", "smoke_own, which lsteamclient lacks, returned %d, not the fake's %d", value, OWN_VALUE);
    if (value == OWN_VALUE + 1) fail("dllmain", "the fake's DllMain ran");
    /* The fake's entry point jumps to lsteamclient's, so a call of it shows
     * as a second attach there. */
    if ((lsteamclient = GetModuleHandleA("lsteamclient.dll"))
        && (value = call(lsteamclient, "dllmain", "smoke_attaches")) != 1)
        fail("dllmain", "lsteamclient's DllMain ran %d times, not once", value);

    check_data(fake);

    snprintf(copy_path, sizeof(copy_path), "%scaps", dir);
    CreateDirectoryA(copy_path, NULL);
    strcat(copy_path, "\\" FAKE_NAME_CAPS);
    if (!CopyFileA(path, copy_path, FALSE))
        fail("caps", "cannot copy %s to %s, error %lu", path, copy_path, GetLastError());
    else if (!(copy = LoadLibraryA(copy_path)))
        fail("caps", "%s did not load, error %lu", copy_path, GetLastError());
    else if (copy == fake)
        fail("caps", "%s loaded as the module of %s", copy_path, FAKE_NAME);
    else if ((value = call(copy, "caps", "smoke_shared")) != LSTEAMCLIENT_VALUE)
        fail("caps", "smoke_shared of %s returned %d, not lsteamclient's %d", copy_path, value, LSTEAMCLIENT_VALUE);

#ifndef _WIN64
    check_image_base(fake, TRUE);
#endif
}

#ifdef _WIN64
static void native(void)
{
    HMODULE fake = LoadLibraryA(FAKE_NAME);
    const unsigned char *code;
    int value;

    if (!fake)
    {
        fail("load", "%s did not load, error %lu", FAKE_NAME, GetLastError());
        return;
    }
    /* smoke_own, which lsteamclient lacks, keeps its code either way. */
    if ((value = call(fake, "dllmain", "smoke_own")) != OWN_VALUE + 1)
        fail("dllmain", "smoke_own returned %d, not %d: the fake's DllMain did not run", value, OWN_VALUE + 1);
    check_data(fake);
    if (!(code = (const void *)GetProcAddress(fake, "smoke_shared")))
        fail("value", "no export smoke_shared");
    else if (code[0] == 0x48 && code[1] == 0xb8)
        fail("value", "smoke_shared starts with the x64 jump 48 b8, not called");
    else if ((value = ((int (*)(void))code)()) != FAKE_VALUE)
        fail("value", "smoke_shared returned %d, not the fake's %d", value, FAKE_VALUE);
}
#endif

int main(int argc, char **argv)
{
    char *p;

    setvbuf(stdout, NULL, _IONBF, 0);
    case_name = argc > 1 ? argv[1] : "";
    if (!GetModuleFileNameA(NULL, dir, MAX_PATH) || !(p = strrchr(dir, '\\')))
    {
        printf(PREFIX "failed: GetModuleFileNameA, error %lu\n", GetLastError());
        return 3;
    }
    p[1] = 0;
    if (!strcmp(case_name, "inert"))
        inert();
    else if (!strcmp(case_name, "redirect"))
        redirect();
#ifdef _WIN64
    else if (!strcmp(case_name, "native"))
        native();
#endif
    else
    {
        printf(PREFIX "usage: steamclient.exe " CASES "\n");
        return 4;
    }
    if (failures) return 3;
    printf(PREFIX "%s check ok\n", case_name);
    return 0;
}

#endif
