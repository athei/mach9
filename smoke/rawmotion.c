/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/postinput.m under the bundled wine to check that posted mouse motion
 * arrives as raw input.
 *
 * It registers its window for raw mouse input and prints "rawmotion waits for
 * motion". postinput then moves the pointer over the window with posted events,
 * clicks at another place and turns the wheel by one notch at a third. The raw
 * motion has to add up to the way of the WM_MOUSEMOVEs to the right until the
 * click, and the click and the notch have to come once each, without motion.
 *
 * winemac took raw motion only from GameController while that reports a mouse,
 * and it does not report posted motion, so no WM_INPUT came (mach9 #551). Raw
 * motion must not come from the position of a click or a notch either: that
 * would count a move twice, or give a jump after a warp of the pointer. On a Mac
 * where GameController reports no mouse the program passes either way.
 *
 * It prints what came, and "rawmotion ok" and exits with 0. It exits with 1 when
 * something is missing or came twice, and with 3 when no input came at all. */

#include <stdio.h>
#include <windows.h>

#define PREFIX "wine-build smoke test: aarch64 "

/* Pixels of the 200 that postinput moves to the right. While the program is busy
 * macOS joins moves, and the first WM_MOUSEMOVE then comes late. */
#define MIN_WAY 50
/* Milliseconds: longer than postinput tries, and how long to wait for a second
 * notch after the first. */
#define INPUT_WAIT 12000
#define END_WAIT 300

static struct
{
    unsigned int count;
    LONG x, y;
} raw;
static unsigned int moves, downs, ups, notches, with_motion;
static POINT first, last, click, notch;
static DWORD end;

static void fail(const char *what)
{
    printf(PREFIX "rawmotion failed: %s (error %lu)\n", what, GetLastError());
    fflush(stdout);
    ExitProcess(1);
}

static void raw_input(HRAWINPUT handle)
{
    RAWINPUT input;
    UINT size = sizeof(input);
    const RAWMOUSE *mouse = &input.data.mouse;

    if (GetRawInputData(handle, RID_INPUT, &input, &size, sizeof(input.header)) == (UINT)-1) fail("GetRawInputData");
    if (input.header.dwType != RIM_TYPEMOUSE) return;
    if (notches && !mouse->usButtonFlags) return;
    if (mouse->usButtonFlags)
    {
        if (mouse->usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) downs++;
        if (mouse->usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) ups++;
        if (mouse->usButtonFlags & RI_MOUSE_WHEEL)
        {
            notches++;
            end = GetTickCount() + END_WAIT;
        }
        if (mouse->lLastX || mouse->lLastY) with_motion++;
    }
    else raw.count++;
    raw.x += mouse->lLastX;
    raw.y += mouse->lLastY;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg)
    {
    case WM_INPUT:
        raw_input((HRAWINPUT)lparam);
        break;
    case WM_LBUTTONDOWN:
        click.x = (short)LOWORD(lparam);
        click.y = (short)HIWORD(lparam);
        return 0;
    case WM_MOUSEWHEEL:
        notch.x = (short)LOWORD(lparam);
        notch.y = (short)HIWORD(lparam);
        ScreenToClient(hwnd, &notch);
        return 0;
    case WM_MOUSEMOVE:
    {
        POINT pos = {(short)LOWORD(lparam), (short)HIWORD(lparam)};

        /* the click and the notch bring their position as a move too */
        if (downs || notches) return 0;
        /* postinput moves only to the right. The window can open where an earlier
         * program's input left the pointer, and get a WM_MOUSEMOVE there first.
         * The raw motion of an event comes before its WM_MOUSEMOVE. */
        if (!moves++ || pos.x < last.x)
        {
            first = pos;
            memset(&raw, 0, sizeof(raw));
        }
        last = pos;
        return 0;
    }
    }
    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

int main(void)
{
    RAWINPUTDEVICE device = {.usUsagePage = 1 /* generic desktop */, .usUsage = 2 /* mouse */};
    WNDCLASSA wc = {0};
    HWND hwnd;
    MSG msg;

    /* raw motion is in pixels */
    SetProcessDPIAware();
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = "rawmotion";
    if (!RegisterClassA(&wc)) fail("RegisterClass");
    if (!(hwnd = CreateWindowExA(0, "rawmotion", "rawmotion", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 200, 700, 500,
                                 NULL, NULL, wc.hInstance, NULL)))
        fail("CreateWindowEx");
    SetForegroundWindow(hwnd);
    device.hwndTarget = hwnd;
    if (!RegisterRawInputDevices(&device, 1, sizeof(device))) fail("RegisterRawInputDevices");
    printf(PREFIX "rawmotion waits for motion\n");
    fflush(stdout);

    end = GetTickCount() + INPUT_WAIT;
    while ((LONG)(end - GetTickCount()) > 0)
    {
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
    }
    printf(PREFIX "rawmotion: %u WM_MOUSEMOVE over %ld,%ld, %u raw moves over %ld,%ld, "
           "%u downs %ld,%ld away, %u ups, %u notches %ld,%ld away, %u of them with motion\n", moves, last.x - first.x, last.y - first.y,
           raw.count, raw.x, raw.y, downs, click.x - last.x, click.y - last.y, ups, notches, notch.x - last.x,
           notch.y - last.y, with_motion);
    if (!moves && !notches)
    {
        printf(PREFIX "rawmotion failed: no input\n");
        return 3;
    }
    if (last.x - first.x < MIN_WAY || raw.x != last.x - first.x || raw.y != last.y - first.y ||
        downs != 1 || ups != 1 || notches != 1 || with_motion)
    {
        printf(PREFIX "rawmotion failed: the raw input is not what was posted\n");
        return 1;
    }
    printf(PREFIX "rawmotion ok\n");
    return 0;
}
