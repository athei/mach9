/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that an input context gets the open status of the
 * macOS input method also when it becomes active after the driver sent it.
 * imm32 gives no key to the input method for a closed context, and Chromium
 * windows, such as Steam's, have no context until a text field gets the focus
 * (mach9 #711).
 *
 * It needs no input method: it activates the layout of an IME that no input
 * source of macOS has, for which the driver keeps the current input source, and
 * posts the message with which the driver sends the status. The first case checks
 * that the message still does that. Each case runs in a thread of its own, with
 * windows that are never shown, and asks ImmProcessKey for the key A, as win32u
 * does for each WM_KEYDOWN. The program prints one line for each check, then
 * "ime open ok", and exits with 0. It exits with 1 after a failed check. */

#include <stdio.h>
#include <windows.h>
#include <imm.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " "

/* include/ntuser.h of Wine */
#define WM_WINE_IME_NOTIFY 0x80000009
#define IMN_WINE_SET_OPEN_STATUS 0x000f

/* Layouts of an IME. The driver counts the ones of its input sources up from 0xe001. */
#define IME_LAYOUT 0xe0fe
#define OTHER_IME_LAYOUT 0xe0fd

BOOL WINAPI ImmProcessKey(HWND, HKL, UINT, LPARAM, DWORD);

static int failures;

static void fail(const char *what)
{
    printf(PREFIX "ime open failed: %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
}

static void activate_layout(WORD id)
{
    HKL layout = (HKL)(LONG_PTR)(LONG)MAKELONG(LOWORD(GetKeyboardLayout(0)), id);

    if (!ActivateKeyboardLayout(layout, 0)) fail("ActivateKeyboardLayout failed");
    if (GetKeyboardLayout(0) != layout) fail("the layout is not active");
    pump();
}

/* What the driver does when the input source of macOS changes. */
static void send_status(BOOL open)
{
    if (!PostMessageW(NULL, WM_WINE_IME_NOTIFY, IMN_WINE_SET_OPEN_STATUS, open)) fail("PostMessage failed");
    pump();
}

static HWND create_window(void)
{
    HWND hwnd = CreateWindowExW(0, L"static", L"imeopen", WS_OVERLAPPEDWINDOW, 0, 0, 200, 100, NULL, NULL, NULL, NULL);
    if (!hwnd) fail("CreateWindowEx failed");
    return hwnd;
}

static void focus(HWND hwnd)
{
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    if (GetFocus() != hwnd) fail("the window has no focus");
    pump();
}

static void set_open(HWND hwnd, BOOL open)
{
    HIMC himc = ImmGetContext(hwnd);
    if (!ImmSetOpenStatus(himc, open)) fail("ImmSetOpenStatus failed");
    ImmReleaseContext(hwnd, himc);
}

static void check(const char *what, HWND hwnd, BOOL want)
{
    HIMC himc = ImmGetContext(hwnd);
    BOOL open = himc && ImmGetOpenStatus(himc);
    BOOL taken = ImmProcessKey(hwnd, GetKeyboardLayout(0), 'A', MAKELONG(1, 0x1e), 0);
    BOOL ok = himc && !open == !want && !taken == !want;

    printf(PREFIX "ime open: %s: %s, open %d, key taken %d%s\n", what, himc ? "context" : "no context", open, taken,
           ok ? "" : want ? ", WRONG, wanted 1 and 1" : ", WRONG, wanted 0 and 0");
    if (!ok) failures++;
    ImmReleaseContext(hwnd, himc);
}

static DWORD WINAPI active_context(void *arg)
{
    HWND hwnd = create_window();

    activate_layout(IME_LAYOUT);
    focus(hwnd);
    send_status(TRUE);
    check("active context, status sent", hwnd, TRUE);
    if (failures) fail("no status from WM_WINE_IME_NOTIFY, compare its number with Wine's include/ntuser.h");
    send_status(FALSE);
    check("active context, closed status sent", hwnd, FALSE);
    DestroyWindow(hwnd);
    return 0;
}

static DWORD WINAPI no_context(void *arg)
{
    HWND hwnd = create_window();

    activate_layout(IME_LAYOUT);
    focus(hwnd);
    ImmAssociateContextEx(hwnd, NULL, 0);
    send_status(TRUE);
    ImmAssociateContextEx(hwnd, NULL, IACE_DEFAULT);
    check("context after the status", hwnd, TRUE);

    set_open(hwnd, FALSE);
    ImmAssociateContextEx(hwnd, NULL, 0);
    ImmAssociateContextEx(hwnd, NULL, IACE_DEFAULT);
    check("context that the program closed", hwnd, FALSE);

    set_open(hwnd, TRUE);
    ImmAssociateContextEx(hwnd, NULL, 0);
    send_status(FALSE);
    ImmAssociateContextEx(hwnd, NULL, IACE_DEFAULT);
    check("context after a closed status", hwnd, FALSE);

    ImmAssociateContextEx(hwnd, NULL, 0);
    activate_layout(OTHER_IME_LAYOUT);
    send_status(TRUE);
    ImmAssociateContextEx(hwnd, NULL, IACE_DEFAULT);
    check("context after a change of the layout", hwnd, TRUE);
    DestroyWindow(hwnd);
    return 0;
}

static DWORD WINAPI same_status(void *arg)
{
    HWND hwnd = create_window();

    activate_layout(IME_LAYOUT);
    focus(hwnd);
    set_open(hwnd, TRUE);
    send_status(FALSE);
    check("opened by the program, first status closed", hwnd, TRUE);

    send_status(TRUE);
    set_open(hwnd, FALSE);
    send_status(TRUE);
    check("closed by the program, same status again", hwnd, FALSE);
    DestroyWindow(hwnd);
    return 0;
}

static HWND other_window;
static int opened;

/* Closes its context when that is opened, and moves the focus away and back. */
static LRESULT CALLBACK closing_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_IME_NOTIFY && wparam == IMN_SETOPENSTATUS)
    {
        HIMC himc = ImmGetContext(hwnd);
        BOOL open = ImmGetOpenStatus(himc);

        ImmReleaseContext(hwnd, himc);
        if (open && ++opened < 5)
        {
            set_open(hwnd, FALSE);
            SetFocus(other_window);
            SetFocus(hwnd);
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI closed_in_handler(void *arg)
{
    HWND hwnd = create_window();

    other_window = create_window();
    ImmAssociateContextEx(other_window, NULL, 0);
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)closing_proc);
    activate_layout(IME_LAYOUT);
    focus(other_window);
    send_status(TRUE);
    focus(hwnd);
    printf(PREFIX "ime open: the context was opened %d times%s\n", opened, opened == 1 ? "" : ", WRONG, wanted 1");
    if (opened != 1) failures++;
    check("closed while it is opened", hwnd, FALSE);
    DestroyWindow(hwnd);
    DestroyWindow(other_window);
    return 0;
}

static DWORD WINAPI two_contexts(void *arg)
{
    HWND first = create_window(), second = create_window();
    HIMC himc = ImmCreateContext();

    activate_layout(IME_LAYOUT);
    ImmAssociateContext(second, himc);
    focus(first);
    send_status(TRUE);
    check("first window", first, TRUE);
    focus(second);
    check("second window with its own context", second, TRUE);
    set_open(second, FALSE);
    focus(first);
    check("first window again", first, TRUE);
    focus(second);
    check("second window, closed by the program", second, FALSE);
    DestroyWindow(second);
    DestroyWindow(first);
    ImmDestroyContext(himc);
    return 0;
}

static DWORD WINAPI no_window(void *arg)
{
    HWND hwnd;

    activate_layout(IME_LAYOUT);
    send_status(TRUE);
    hwnd = create_window();
    focus(hwnd);
    check("window made after the status", hwnd, TRUE);
    DestroyWindow(hwnd);
    return 0;
}

static DWORD WINAPI other_thread(void *arg)
{
    HWND hwnd = create_window();

    activate_layout(IME_LAYOUT);
    send_status(TRUE);
    focus(hwnd);
    check("window of another thread", hwnd, TRUE);
    DestroyWindow(hwnd);
    return 0;
}

/* Run a thread, and handle the messages that it sends to this one. */
static void run(LPTHREAD_START_ROUTINE proc)
{
    HANDLE thread = CreateThread(NULL, 0, proc, NULL, 0, NULL);

    if (!thread) fail("CreateThread failed");
    while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_ALLINPUT) != WAIT_OBJECT_0) pump();
    CloseHandle(thread);
}

static DWORD WINAPI two_threads(void *arg)
{
    HWND hwnd = create_window();

    activate_layout(IME_LAYOUT);
    focus(hwnd);
    send_status(TRUE);
    set_open(hwnd, FALSE);
    run(other_thread);
    focus(hwnd);
    check("window of the first thread, closed by the program", hwnd, FALSE);
    DestroyWindow(hwnd);
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    run(active_context);
    run(no_context);
    run(same_status);
    run(closed_in_handler);
    run(two_contexts);
    run(no_window);
    run(two_threads);
    if (failures)
    {
        printf(PREFIX "ime open failed: %d checks\n", failures);
        return 1;
    }
    printf(PREFIX "ime open ok\n");
    return 0;
}
