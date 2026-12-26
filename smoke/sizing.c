/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/postinput.m under the bundled wine to check that a program may wait for
 * its render thread while the user resizes its window.
 *
 * It shows a window that a second thread clears and swaps with OpenGL in a
 * loop, prints "sizing ready" and handles messages. postinput then drags one of
 * the window's edges. Until that begins, the window moves to another place now
 * and then. For each WM_SIZING the program waits until the second
 * thread has swapped two more frames, as a program does that renders the new
 * size before it lets the resize go on. From each WM_SIZE until the next
 * WM_SIZING it changes its window style, and draws into a child window and
 * destroys it. winemac waits for the Cocoa window in each of these, so most
 * WM_SIZING arrive during such a wait.
 *
 * winemac used to send WM_SIZING with its window data locked, directly and
 * while it waited for the Cocoa window. Presenting takes the same lock, so no
 * frame came until the handler gave up. The same happened under win32u's lock
 * for client surfaces, which it holds while winemac frees the one of a
 * destroyed window.
 *
 * It prints how many WM_SIZING came and the longest wait, and "sizing ok" and
 * exits with 0 once the resize ended. It exits with 1 when a wait took longer
 * than FRAME_WAIT or a call failed, and with 3 when no resize came. */

#include <stdio.h>
#include <windows.h>
#include <GL/gl.h>

#define PREFIX "wine-build smoke test: aarch64 "

/* Milliseconds: two frames take up to about 10, and more on a loaded machine. */
#define FRAME_WAIT 2000
/* several times the pause between two steps of postinput */
#define CHANGE_TIME 100
/* postinput gives up before this */
#define RESIZE_WAIT 15000
/* how long the window stays in one place while nothing resizes it */
#define PLACE_WAIT 1500
/* More than the 4 pixels by which the Cocoa window is smaller than the window
 * on each side: postinput points inside of those. */
#define EDGE 8

static volatile LONG frames, quit;
static unsigned int sizings;
static double longest;
static BOOL ended;

static void fail(const char *what)
{
    printf(PREFIX "sizing failed: %s (error %lu)\n", what, GetLastError());
    fflush(stdout);
    ExitProcess(1);
}

/* GetTickCount moves in steps longer than two frames take. */
static double now_ms(void)
{
    LARGE_INTEGER now, freq;

    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return now.QuadPart * 1000.0 / freq.QuadPart;
}

static void wait_frames(void)
{
    double start = now_ms(), elapsed;
    LONG first = frames;

    while (frames - first < 2 && now_ms() - start < FRAME_WAIT) Sleep(1);
    if ((elapsed = now_ms() - start) > longest) longest = elapsed;
    if (frames - first < 2)
    {
        printf(PREFIX "sizing failed: no frame within %d ms of WM_SIZING %u\n", FRAME_WAIT, sizings);
        fflush(stdout);
        ExitProcess(1);
    }
}

static void set_pixel_format(HDC hdc)
{
    PIXELFORMATDESCRIPTOR pfd = {0};

    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 24;
    if (!SetPixelFormat(hdc, ChoosePixelFormat(hdc, &pfd), &pfd)) fail("SetPixelFormat");
}

/* Draw a frame into a child window and destroy it. */
static void draw_child(HWND parent)
{
    static HGLRC context;
    HWND hwnd;
    HDC hdc;

    if (!(hwnd = CreateWindowExA(0, "static", NULL, WS_CHILD | WS_VISIBLE, 0, 0, 64, 64, parent, NULL, NULL, NULL)))
        fail("CreateWindowEx of a child");
    hdc = GetDC(hwnd);
    set_pixel_format(hdc);
    if (!context && !(context = wglCreateContext(hdc))) fail("wglCreateContext for a child");
    if (!wglMakeCurrent(hdc, context)) fail("wglMakeCurrent for a child");
    glClear(GL_COLOR_BUFFER_BIT);
    if (!SwapBuffers(hdc)) fail("SwapBuffers of a child");
    wglMakeCurrent(NULL, NULL);
    ReleaseDC(hwnd, hdc);
    DestroyWindow(hwnd);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    unsigned int count;
    double start;

    switch (msg)
    {
    case WM_SIZING:
        sizings++;
        wait_frames();
        return TRUE;
    case WM_SIZE:
        for (count = sizings, start = now_ms(); count && count == sizings && now_ms() - start < CHANGE_TIME;)
        {
            /* a style bit that means nothing for a toplevel */
            SetWindowLongA(hwnd, GWL_STYLE, GetWindowLongA(hwnd, GWL_STYLE) ^ 1);
            draw_child(hwnd);
        }
        return 0;
    case WM_EXITSIZEMOVE:
        ended = sizings != 0;
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI render_thread(void *arg)
{
    HDC hdc = GetDC(arg);
    HGLRC context;

    set_pixel_format(hdc);
    if (!(context = wglCreateContext(hdc))) fail("wglCreateContext");
    if (!wglMakeCurrent(hdc, context)) fail("wglMakeCurrent");
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    while (!quit)
    {
        glClear(GL_COLOR_BUFFER_BIT);
        if (!SwapBuffers(hdc)) fail("SwapBuffers");
        InterlockedIncrement(&frames);
    }
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(context);
    return 0;
}

/* Move the window to the next place, for postinput to find one where no other
 * window covers its edges, unless the pointer is at an edge to drag it. */
static void next_place(HWND hwnd)
{
    static const POINT places[] = {{900, 200}, {200, 500}, {900, 500}, {550, 350}, {200, 200}};
    static unsigned int next;
    RECT rect, inner;
    POINT pointer;

    GetWindowRect(hwnd, &rect);
    inner = rect;
    InflateRect(&rect, EDGE, EDGE);
    InflateRect(&inner, -EDGE, -EDGE);
    GetCursorPos(&pointer);
    if (PtInRect(&rect, pointer) && !PtInRect(&inner, pointer)) return;
    SetWindowPos(hwnd, HWND_TOP, places[next].x, places[next].y, 0, 0, SWP_NOSIZE);
    next = (next + 1) % ARRAYSIZE(places);
}

int main(void)
{
    WNDCLASSA wc = {0};
    HANDLE thread;
    DWORD start;
    HWND hwnd;
    MSG msg;

    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "sizing";
    if (!RegisterClassA(&wc)) fail("RegisterClass");
    if (!(hwnd = CreateWindowExA(0, "sizing", "sizing", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 200, 200, 400, 300, NULL,
                                 NULL, wc.hInstance, NULL)))
        fail("CreateWindowEx");
    SetForegroundWindow(hwnd);
    if (!(thread = CreateThread(NULL, 0, render_thread, hwnd, 0, NULL))) fail("CreateThread");

    for (start = GetTickCount(); !ended && GetTickCount() - start < RESIZE_WAIT;)
    {
        static DWORD placed;
        static BOOL ready;

        if (!ready && frames >= 10)
        {
            ready = TRUE;
            printf(PREFIX "sizing ready\n");
            fflush(stdout);
            placed = GetTickCount();
        }
        if (ready && !sizings && GetTickCount() - placed > PLACE_WAIT)
        {
            next_place(hwnd);
            placed = GetTickCount();
        }
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
    }
    printf(PREFIX "sizing: %u WM_SIZING, longest wait for two frames %.1f ms\n", sizings, longest);
    if (!ended)
    {
        printf(PREFIX "sizing failed: %s\n", sizings ? "the resize did not end" : "no resize");
        return sizings ? 1 : 3;
    }
    quit = 1;
    if (WaitForSingleObject(thread, FRAME_WAIT)) fail("the render thread did not end");
    printf(PREFIX "sizing ok\n");
    return 0;
}
