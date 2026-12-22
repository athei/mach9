/* The program bundle-wine.sh builds for aarch64 and runs through
 * smoke/wincapture.c under the bundled wine, with EmulateModeset on, to check
 * the color key of a layered window that win32u scales.
 *
 * Run as "colorkey.exe <quit file>", it changes the mode to 640x480 with
 * CDS_FULLSCREEN, so that win32u scales each window to the display, and shows
 * a popup whose left half is red and whose right half is blue, with red as
 * its color key. It prints "colorkey drawing" and handles messages until the
 * quit file exists, which wincapture creates after it captured the window:
 * its left half has to be transparent and its right half blue. Before win32u
 * passed the key on with its red and blue in order, the left half was red and
 * the right one transparent. Then the program restores the mode, prints
 * "colorkey ok" and exits with 0. A failed call prints why and exits with
 * 1. */

#include <stdio.h>
#include <windows.h>

#define PREFIX "wine-build smoke test: aarch64 "
#define WIDTH 300
#define HEIGHT 200

static void fail(const char *what)
{
    printf(PREFIX "colorkey failed: %s (error %lu)\n", what, GetLastError());
    ExitProcess(1);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    static const RECT left = {0, 0, WIDTH / 2, HEIGHT}, right = {WIDTH / 2, 0, WIDTH, HEIGHT};
    PAINTSTRUCT ps;
    HBRUSH brush;

    if (msg != WM_PAINT) return DefWindowProcA(hwnd, msg, wparam, lparam);
    BeginPaint(hwnd, &ps);
    brush = CreateSolidBrush(RGB(255, 0, 0));
    FillRect(ps.hdc, &left, brush);
    DeleteObject(brush);
    brush = CreateSolidBrush(RGB(0, 0, 255));
    FillRect(ps.hdc, &right, brush);
    DeleteObject(brush);
    EndPaint(hwnd, &ps);
    return 0;
}

/* Handle messages for some milliseconds, or, with a file, until it exists. */
static void pump(DWORD timeout, const char *file)
{
    DWORD start = GetTickCount();
    MSG msg;

    while (GetTickCount() - start < timeout)
    {
        if (file && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) return;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 50, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
    }
    if (file) fail("timed out waiting for the quit file");
}

int main(int argc, char **argv)
{
    DEVMODEA mode = {.dmSize = sizeof(mode)};
    WNDCLASSA wc = {0};
    HWND hwnd;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 2) fail("usage: colorkey.exe <quit file>");

    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    mode.dmPelsWidth = 640;
    mode.dmPelsHeight = 480;
    if (ChangeDisplaySettingsExA(NULL, &mode, NULL, CDS_FULLSCREEN, NULL) != DISP_CHANGE_SUCCESSFUL)
        fail("ChangeDisplaySettingsEx");

    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "colorkey";
    if (!RegisterClassA(&wc)) fail("RegisterClass");
    if (!(hwnd = CreateWindowExA(WS_EX_LAYERED, "colorkey", "colorkey", WS_POPUP, 100, 100, WIDTH, HEIGHT,
                                 NULL, NULL, wc.hInstance, NULL)))
        fail("CreateWindowEx");
    if (!SetLayeredWindowAttributes(hwnd, RGB(255, 0, 0), 0, LWA_COLORKEY)) fail("SetLayeredWindowAttributes");
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    pump(300, NULL);

    printf(PREFIX "colorkey drawing\n");
    pump(10000, argv[1]);
    DestroyWindow(hwnd);
    ChangeDisplaySettingsExA(NULL, NULL, NULL, 0, NULL);
    printf(PREFIX "colorkey ok\n");
    return 0;
}
