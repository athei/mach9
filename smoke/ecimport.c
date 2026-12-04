/* The program bundle-wine.sh builds as ARM64EC code and runs under the bundled
 * wine to check that ARM64EC code reaches an imported memmove and memset that
 * are x64 code, as those of Microsoft's ARM64X vcruntime140.dll are in their
 * ARM64EC view.
 *
 * The compiler turns the calls below into calls of memcpy, memmove and memset
 * of its own and emits no exit thunk for them. Unless another object of the
 * link calls the function with an exit thunk, the linker's check thunk of the
 * import then passes the image base as the exit thunk, and ntdll's
 * __os_arm64x_check_icall has to use an exit thunk of its own for an x64
 * target instead of branching there. memcpy gets one from another object of
 * the link, so the check rests on memmove and memset, and it fails when
 * neither import lacks an exit thunk, as it would then test nothing.
 *
 * Built with -DECIMPORT_DLL for x86_64, this source is ecimportx64.dll, which
 * exports the three functions as x64 code and counts their calls. The program
 * links against an ARM64EC import library of it before the C runtime, so its
 * own calls of the three go there. It prints, for each import, whether its
 * check thunk has an exit thunk, then fills, copies and moves a buffer by
 * sizes the compiler cannot see, checks the bytes and that the DLL counted
 * each call, and prints "ecimport check ok". A failure prints why and exits
 * with 3; a branch to the image base ends the process with an access
 * violation.
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define PREFIX "wine-build smoke test: x86_64 "

#ifdef ECIMPORT_DLL

/* exported through the directive, as dllexport on a declaration of the C
 * runtime's headers draws a warning */
__asm__(".section .drectve\n\t"
        ".ascii \" -export:memcpy -export:memmove -export:memset\"\n\t"
        ".text");

__declspec(dllexport) volatile LONG ecimport_calls;

void *memcpy(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = dst;
    const unsigned char *s = src;

    ecimport_calls++;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    volatile unsigned char *d = dst;
    const unsigned char *s = src;

    ecimport_calls++;
    if (d < s)
        while (n--) *d++ = *s++;
    else
        while (n--) d[n] = s[n];
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    volatile unsigned char *d = dst;

    ecimport_calls++;
    while (n--) *d++ = c;
    return dst;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, void *reserved)
{
    return TRUE;
}

#else

/* What the check thunk the auxiliary IAT starts with for the program's import
 * of name from ecimportx64.dll (adrp x11; ldr x11; adrp x10; add x10; b)
 * loads into x10. */
static const char *exit_thunk(const char *name)
{
    char *base = (char *)GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dirs = nt->OptionalHeader.DataDirectory;
    IMAGE_LOAD_CONFIG_DIRECTORY64 *cfg = (void *)(base + dirs[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress);
    IMAGE_IMPORT_DESCRIPTOR *imp = (void *)(base + dirs[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    const ULONG *metadata;
    UINT32 *thunk;
    UINT64 page;

    if (!dirs[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress || !cfg->CHPEMetadataPointer)
        return "unknown (no ARM64EC metadata)";
    metadata = (const ULONG *)cfg->CHPEMetadataPointer;
    for (; imp->Name; imp++)
    {
        IMAGE_THUNK_DATA64 *names = (void *)(base + imp->OriginalFirstThunk);
        ULONG i;

        if (_stricmp(base + imp->Name, "ecimportx64.dll")) continue;
        for (i = 0; names[i].u1.AddressOfData; i++)
        {
            if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal)) continue;
            if (strcmp((char *)((IMAGE_IMPORT_BY_NAME *)(base + names[i].u1.AddressOfData))->Name, name))
                continue;
            /* metadata[19] is AuxiliaryIATCopy, indexed like the IAT */
            thunk = *(UINT32 **)(base + metadata[19] + imp->FirstThunk + i * 8
                                 - dirs[IMAGE_DIRECTORY_ENTRY_IAT].VirtualAddress);
            if ((thunk[2] & 0x9f00001f) != 0x9000000a) return "unknown (not a check thunk)";
            /* the adrp's 21-bit page offset, sign-extended */
            page = (UINT64)(((INT64)((thunk[2] >> 5 & 0x7ffff) << 2 | (thunk[2] >> 29 & 3)) << 43) >> 31);
            if ((((UINT64)&thunk[2]) & ~(UINT64)0xfff) + page + (thunk[3] >> 10 & 0xfff) == (UINT64)base)
                return "none, the image base";
            return "present";
        }
    }
    return "unknown (no such import)";
}

int main(int argc, char **argv)
{
    static const char *names[] = { "memcpy", "memmove", "memset" };
    static const char none[] = "none, the image base";
    volatile size_t size = 64 + argc;
    unsigned char src[128], dst[128];
    volatile LONG *calls = (volatile LONG *)GetProcAddress(GetModuleHandleA("ecimportx64.dll"), "ecimport_calls");
    const char *thunk;
    int without = 0;
    LONG before;
    size_t i;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!calls)
    {
        printf(PREFIX "ecimport failed: ecimportx64.dll is not loaded\n");
        return 3;
    }
    for (i = 0; i < ARRAYSIZE(names); i++)
    {
        thunk = exit_thunk(names[i]);
        printf(PREFIX "ecimport %s exit thunk: %s\n", names[i], thunk);
        if (i && !strcmp(thunk, none)) without++;
    }
    /* memcpy gets an exit thunk from another object of the link */
    if (!without)
    {
        printf(PREFIX "ecimport failed: memmove and memset both have an exit thunk, the check tests nothing\n");
        return 3;
    }
    before = *calls;
    for (i = 0; i < sizeof(src); i++) src[i] = i;
    memset(dst, 0xcc, size);
    memcpy(dst, src, size / 2);
    memmove(dst + 1, dst, size - 1);
    for (i = 0; i < size; i++)
    {
        unsigned char want = !i ? 0 : i - 1 < size / 2 ? i - 1 : 0xcc;

        if (dst[i] != want)
        {
            printf(PREFIX "ecimport failed: byte %u is %u, not %u\n", (unsigned)i, dst[i], want);
            return 3;
        }
    }
    if (*calls - before != 3)
    {
        printf(PREFIX "ecimport failed: ecimportx64.dll counted %ld calls, not 3\n", *calls - before);
        return 3;
    }
    printf(PREFIX "ecimport check ok\n");
    return 0;
}

#endif
