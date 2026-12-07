/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that an exe whose base relocation directory
 * points at no relocation data stays at its preferred base. NSIS installers
 * built with a mingw stub have such a directory: makensis grows .ndata and
 * moves the sections after it without updating the directory, which then
 * points into the zero fill of .ndata. Moved to another address, such an exe
 * gets no fixups and crashes at its first absolute address. Windows keeps it
 * at its preferred base.
 *
 * self_ptr holds its own address and gets a base relocation. With the
 * arguments "stale <file>" the program writes a copy of its own exe to <file>
 * whose directory points into the zero fill of the first section that has
 * enough of it (.data, whose tail holds .bss), with size and flags left as
 * they are. Without arguments it reports where it runs: the module, the
 * preferred base from the exe's file (the loader rewrites the one in memory),
 * then "pointers consistent (at preferred base)" or "pointers consistent
 * (moved and fixed up)" and exit code 0, or "pointers broken" and exit code 1.
 * A failed step prints why and exits with 1. */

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

#define PREFIX "wine-build smoke test: " ARCH " reloc: "

volatile char zero_fill[0x10000]; /* .bss, the zero fill the copy's directory points into */
static void *volatile self_ptr = (void *)&self_ptr;

static void fail(const char *what)
{
    printf(PREFIX "failed: %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

/* read_own_file <size>: the bytes of the program's own exe */
static unsigned char *read_own_file(DWORD *size)
{
    char path[MAX_PATH];
    unsigned char *data;
    HANDLE file;
    DWORD got;

    if (!GetModuleFileNameA(NULL, path, MAX_PATH)) fail("GetModuleFileName");
    file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) fail("cannot open the exe");
    *size = GetFileSize(file, NULL);
    if (*size == INVALID_FILE_SIZE) fail("cannot size the exe");
    data = malloc(*size);
    if (!data) fail("out of memory");
    if (!ReadFile(file, data, *size, &got, NULL) || got != *size) fail("cannot read the exe");
    CloseHandle(file);
    return data;
}

static IMAGE_NT_HEADERS *nt_headers(unsigned char *data, DWORD size)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)data;
    IMAGE_NT_HEADERS *nt;

    if (size < sizeof(*dos) || dos->e_magic != IMAGE_DOS_SIGNATURE) fail("no MZ header");
    if ((DWORD)dos->e_lfanew > size - sizeof(*nt)) fail("no PE header");
    nt = (IMAGE_NT_HEADERS *)(data + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) fail("no PE header");
    return nt;
}

static int write_stale_copy(const char *out)
{
    IMAGE_SECTION_HEADER *sec;
    IMAGE_DATA_DIRECTORY *rel;
    IMAGE_NT_HEADERS *nt;
    unsigned char *data;
    DWORD size, written, old, target = 0;
    HANDLE file;
    WORD i;

    data = read_own_file(&size);
    nt = nt_headers(data, size);
    rel = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    if (!rel->VirtualAddress || !rel->Size) fail("the exe has no base relocation directory");
    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections && !target; i++)
        if (sec[i].Misc.VirtualSize > sec[i].SizeOfRawData + rel->Size)
            target = sec[i].VirtualAddress + sec[i].SizeOfRawData;
    if (!target) fail("the exe has no section with zero fill for the directory");
    old = rel->VirtualAddress;
    rel->VirtualAddress = target;

    file = CreateFileA(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) fail("cannot create the copy");
    if (!WriteFile(file, data, size, &written, NULL) || written != size) fail("cannot write the copy");
    CloseHandle(file);
    printf(PREFIX "wrote %s, directory %#lx -> %#lx (zero fill), size %#lx\n", out, old, target, rel->Size);
    return 0;
}

int main(int argc, char **argv)
{
    HMODULE mod = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)mod + ((IMAGE_DOS_HEADER *)mod)->e_lfanew);
    IMAGE_DATA_DIRECTORY *rel = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    unsigned char *data;
    ULONG_PTR pref;
    DWORD size;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 3 && !strcmp(argv[1], "stale")) return write_stale_copy(argv[2]);

    data = read_own_file(&size);
    pref = nt_headers(data, size)->OptionalHeader.ImageBase;
    printf(PREFIX "module %p, preferred base %p, directory %#lx size %#lx, zero fill %d\n",
           (void *)mod, (void *)pref, rel->VirtualAddress, rel->Size, zero_fill[0]);
    printf(PREFIX "self_ptr at %p holds %p\n", (void *)&self_ptr, self_ptr);
    if (self_ptr != (void *)&self_ptr)
    {
        printf(PREFIX "pointers broken: moved without fixups\n");
        return 1;
    }
    printf(PREFIX "pointers consistent (%s)\n",
           (ULONG_PTR)mod == pref ? "at preferred base" : "moved and fixed up");
    return 0;
}
