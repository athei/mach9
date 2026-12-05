/* The program bundle-wine.sh builds for i686 and runs under the bundled wine
 * on Zink to check that a release of every client pointer range of the share
 * group by another thread frees the range of an unmapped buffer and keeps
 * the range of a mapped one (mach9 #271, #272).
 *
 * In a 32-bit process Wine's opengl32 maps every buffer through
 * GL_MESA_map_buffer_client_pointer: Mesa's threaded context keeps the CPU
 * storage of a small buffer in a range of 32-bit address space Wine gives it.
 * When a context is deleted, and when a thread exits with a context current,
 * Wine calls glReleaseClientPointerRangeMESA with
 * GL_CLIENT_POINTER_RELEASE_ALL_MESA until it returns nothing, and frees each
 * range it gets. Mesa may hand out the range of a buffer only while no
 * transfer uses it.
 *
 * The main thread creates two 256-byte GL_DYNAMIC_DRAW buffers. It maps the
 * first, writes a pattern and unmaps it, keeping the old pointer. It maps the
 * second, writes a pattern, unmaps it and maps it again, keeping the pointer.
 * A second thread makes a context of the same share group current and then,
 * in the mode "delete", releases it and deletes it, or in the mode "exit"
 * exits with it current. The main thread then checks that the old
 * page of the first buffer is free, that the mapped page of the second is
 * still committed, reads the first pattern through the pointer, writes a
 * second one, unmaps the buffer and reads it back with glGetBufferSubData.
 *
 * Mesa's threaded context counted a transfer of the CPU storage only when it
 * attached the storage to a range and uncounted it at every unmap, so the
 * second map had a count of 0, and Wine freed the mapped range: the program
 * exited with status 7 (FAIL_FREED) in 3 of 3 runs on such a Mesa (#271).
 * Wine's WoW64 thread detach looked for the current context in the 32-bit
 * TEB as if it were the 64-bit one, found none and released nothing, so with
 * "exit" the old page of the first buffer stayed committed (FAIL_KEPT, #272).
 *
 * The exit status names the first step that failed (enum below); each
 * failure also prints a line. The first argument, when given, must be part
 * of GL_RENDERER; the second is the mode, "delete" when it is not "exit". */

#include <stdio.h>
#include <string.h>
#include <windows.h>
#include <GL/gl.h>

#if defined(__i386__)
#define ARCH "i686"
#else
#error "the check needs a 32-bit process"
#endif

#define SIZE 256

#define GL_ARRAY_BUFFER 0x8892
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_MAP_READ_BIT 0x0001
#define GL_MAP_WRITE_BIT 0x0002

typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;
typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef void (APIENTRY *PFN_glGenBuffers)(GLsizei, GLuint *);
typedef void (APIENTRY *PFN_glBindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *PFN_glBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
typedef void *(APIENTRY *PFN_glMapBufferRange)(GLenum, GLintptr, GLsizeiptr, GLbitfield);
typedef GLboolean (APIENTRY *PFN_glUnmapBuffer)(GLenum);
typedef void (APIENTRY *PFN_glGetBufferSubData)(GLenum, GLintptr, GLsizeiptr, void *);

enum
{
    FAIL_WINDOW = 1,
    FAIL_CONTEXT,
    FAIL_RENDERER,
    FAIL_FUNCTIONS,
    FAIL_MAP,
    FAIL_THREAD,
    FAIL_FREED,
    FAIL_CONTENT,
    FAIL_UNMAP,
    FAIL_READBACK,
    FAIL_KEPT,
};

static HDC dc;
static HGLRC shared;
static BOOL exit_current;

static PFN_glGenBuffers pglGenBuffers;
static PFN_glBindBuffer pglBindBuffer;
static PFN_glBufferData pglBufferData;
static PFN_glMapBufferRange pglMapBufferRange;
static PFN_glUnmapBuffer pglUnmapBuffer;
static PFN_glGetBufferSubData pglGetBufferSubData;

static void fill(BYTE *data, BYTE seed)
{
    int i;

    for (i = 0; i < SIZE; i++) data[i] = (BYTE)(seed + i * 7);
}

/* The index of the first byte of <data> that differs from fill(<seed>), or -1. */
static int mismatch(const BYTE *data, BYTE seed)
{
    BYTE want[SIZE];
    int i;

    fill(want, seed);
    for (i = 0; i < SIZE; i++)
        if (data[i] != want[i]) return i;
    return -1;
}

/* Use the shared context and delete it, or exit with it current. Both make
 * Wine's opengl32 release every client pointer range of the share group. */
static DWORD WINAPI release_thread(void *arg)
{
    if (!wglMakeCurrent(dc, shared))
    {
        printf("wine-build smoke test: " ARCH " the second thread cannot use its context, error %lu\n",
               GetLastError());
        return 1;
    }
    if (exit_current) return 0;
    if (!wglMakeCurrent(NULL, NULL))
    {
        printf("wine-build smoke test: " ARCH " the second thread cannot release its context, error %lu\n",
               GetLastError());
        return 1;
    }
    if (!wglDeleteContext(shared))
    {
        printf("wine-build smoke test: " ARCH " the second thread cannot delete its context, error %lu\n",
               GetLastError());
        return 1;
    }
    return 0;
}

static void *map(void)
{
    return pglMapBufferRange(GL_ARRAY_BUFFER, 0, SIZE, GL_MAP_READ_BIT | GL_MAP_WRITE_BIT);
}

int main(int argc, char **argv)
{
    PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1,
        PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32,
        0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 24, 8, 0, PFD_MAIN_PLANE, 0, 0, 0, 0 };
    PFN_wglCreateContextAttribsARB create_context_attribs;
    static const int attribs[] = { 0 };
    MEMORY_BASIC_INFORMATION info;
    BYTE back[SIZE];
    const char *renderer, *mode;
    WNDCLASSA wc = {0};
    DWORD code = 0;
    HANDLE thread;
    HGLRC ctx;
    GLuint buffers[2];
    BYTE *ptr, *old;
    int format, at;
    HWND hwnd;

    setvbuf(stdout, NULL, _IONBF, 0);
    exit_current = argc > 2 && !strcmp(argv[2], "exit");
    mode = exit_current ? "exits with a context current" : "deletes a context";

    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "wine-build-glclientptr";
    if (!RegisterClassA(&wc) ||
        !(hwnd = CreateWindowA(wc.lpszClassName, "wine-build client pointer smoke test",
                               WS_OVERLAPPEDWINDOW, 100, 100, 64, 64,
                               NULL, NULL, wc.hInstance, NULL)))
    {
        printf("wine-build smoke test: " ARCH " cannot create a window, error %lu\n", GetLastError());
        return FAIL_WINDOW;
    }
    dc = GetDC(hwnd);
    if (!(format = ChoosePixelFormat(dc, &pfd)) || !SetPixelFormat(dc, format, &pfd) ||
        !(ctx = wglCreateContext(dc)) || !wglMakeCurrent(dc, ctx))
    {
        printf("wine-build smoke test: " ARCH " no context (pixel format %d), error %lu\n", format,
               GetLastError());
        return FAIL_CONTEXT;
    }
    renderer = (const char *)glGetString(GL_RENDERER);
    printf("wine-build smoke test: " ARCH " GL_RENDERER: %s\n", renderer ? renderer : "(null)");
    if (argc > 1 && (!renderer || !strstr(renderer, argv[1])))
    {
        printf("wine-build smoke test: " ARCH " renderer is not %s\n", argv[1]);
        return FAIL_RENDERER;
    }

    create_context_attribs = (PFN_wglCreateContextAttribsARB)(void *)
        wglGetProcAddress("wglCreateContextAttribsARB");
    pglGenBuffers = (PFN_glGenBuffers)(void *)wglGetProcAddress("glGenBuffers");
    pglBindBuffer = (PFN_glBindBuffer)(void *)wglGetProcAddress("glBindBuffer");
    pglBufferData = (PFN_glBufferData)(void *)wglGetProcAddress("glBufferData");
    pglMapBufferRange = (PFN_glMapBufferRange)(void *)wglGetProcAddress("glMapBufferRange");
    pglUnmapBuffer = (PFN_glUnmapBuffer)(void *)wglGetProcAddress("glUnmapBuffer");
    pglGetBufferSubData = (PFN_glGetBufferSubData)(void *)wglGetProcAddress("glGetBufferSubData");
    if (!create_context_attribs || !pglGenBuffers || !pglBindBuffer || !pglBufferData ||
        !pglMapBufferRange || !pglUnmapBuffer || !pglGetBufferSubData)
    {
        printf("wine-build smoke test: " ARCH " misses a GL or WGL function\n");
        return FAIL_FUNCTIONS;
    }
    if (!(shared = create_context_attribs(dc, ctx, attribs)))
    {
        printf("wine-build smoke test: " ARCH " no shared context, error %lu\n", GetLastError());
        return FAIL_CONTEXT;
    }

    pglGenBuffers(2, buffers);
    pglBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    pglBufferData(GL_ARRAY_BUFFER, SIZE, NULL, GL_DYNAMIC_DRAW);
    if (!(old = map()))
    {
        printf("wine-build smoke test: " ARCH " the map of the unmapped buffer failed, GL error %#x\n",
               glGetError());
        return FAIL_MAP;
    }
    fill(old, 3);
    if (!pglUnmapBuffer(GL_ARRAY_BUFFER))
    {
        printf("wine-build smoke test: " ARCH " the unmap of the unmapped buffer failed, GL error %#x\n",
               glGetError());
        return FAIL_UNMAP;
    }

    pglBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    pglBufferData(GL_ARRAY_BUFFER, SIZE, NULL, GL_DYNAMIC_DRAW);

    if (!(ptr = map()))
    {
        printf("wine-build smoke test: " ARCH " the first map failed, GL error %#x\n", glGetError());
        return FAIL_MAP;
    }
    fill(ptr, 1);
    if (!pglUnmapBuffer(GL_ARRAY_BUFFER))
    {
        printf("wine-build smoke test: " ARCH " the first unmap failed, GL error %#x\n", glGetError());
        return FAIL_UNMAP;
    }
    if (!(ptr = map()))
    {
        printf("wine-build smoke test: " ARCH " the second map failed, GL error %#x\n", glGetError());
        return FAIL_MAP;
    }

    if (!(thread = CreateThread(NULL, 0, release_thread, NULL, 0, NULL)) ||
        WaitForSingleObject(thread, 10000) != WAIT_OBJECT_0 ||
        !GetExitCodeThread(thread, &code) || code)
    {
        printf("wine-build smoke test: " ARCH " the second thread failed (exit code %lu), error %lu\n",
               code, GetLastError());
        return FAIL_THREAD;
    }
    CloseHandle(thread);

    if (!VirtualQuery(old, &info, sizeof(info)) || info.State != MEM_FREE)
    {
        printf("wine-build smoke test: " ARCH " the range of the unmapped buffer at %p was not freed (state %#lx)\n",
               old, info.State);
        return FAIL_KEPT;
    }
    if (!VirtualQuery(ptr, &info, sizeof(info)) || info.State != MEM_COMMIT)
    {
        printf("wine-build smoke test: " ARCH " the mapped buffer at %p was freed while mapped (state %#lx)\n",
               ptr, info.State);
        return FAIL_FREED;
    }
    if ((at = mismatch(ptr, 1)) >= 0)
    {
        printf("wine-build smoke test: " ARCH " the mapped buffer lost its data at byte %d\n", at);
        return FAIL_CONTENT;
    }
    fill(ptr, 2);
    if (!pglUnmapBuffer(GL_ARRAY_BUFFER))
    {
        printf("wine-build smoke test: " ARCH " the second unmap failed, GL error %#x\n", glGetError());
        return FAIL_UNMAP;
    }
    memset(back, 0, sizeof(back));
    pglGetBufferSubData(GL_ARRAY_BUFFER, 0, SIZE, back);
    if ((at = mismatch(back, 2)) >= 0)
    {
        printf("wine-build smoke test: " ARCH " glGetBufferSubData read byte %d as %u after the unmap\n",
               at, back[at]);
        return FAIL_READBACK;
    }

    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(ctx);
    ReleaseDC(hwnd, dc);
    DestroyWindow(hwnd);
    printf("wine-build smoke test: " ARCH " when another thread %s, an unmapped client pointer buffer"
           " loses its range and a mapped one keeps its memory\n", mode);
    return 0;
}
