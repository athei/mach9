/* The large program whose start the coldstart workload of engine.c times. It
 * has 8192 functions, each with constants of its own, and runs each once, as
 * a game's start runs code that no emulator has seen before, so most of the
 * time goes into the first translation of its code. It imports the DLLs of a
 * typical game, Direct3D 11 included, and calls one function of each, so its
 * start loads them.
 *
 * engine.sh builds it as coldstart-<arch>.exe. It exits with 0 when the
 * functions returned what they should, else 1. */

#define COBJMACROS
#include <winsock2.h>
#include <windows.h>
#include <initguid.h>
#include <commctrl.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mmsystem.h>
#include <shlobj.h>

/* Returns x plus <n>, by way of steps that cancel out: a loop, branches and
 * loads and stores. noinline, and volatile state, keep each function a
 * function of its own with all its steps. */
static volatile unsigned int state[64];

#define FUNCTION(n) \
    static __attribute__((noinline)) unsigned int f##n(unsigned int x) \
    { \
        unsigned int i, a = x ^ (0x##n * 0x9e3779b1u), b = 0x##n; \
        for (i = 0; i < 2; i++) \
        { \
            state[(a + i) & 63] = b + i; \
            a += state[(a + i) & 63] - b; \
            if (a & 0x10) a ^= 0x##n##u << 4; \
            else a ^= ~(0x##n##u << 4); \
            b = (b << 5 | b >> 27) + 0x1##n##u; \
        } \
        state[b & 63] = a; \
        return state[b & 63] - a + x + 0x##n; \
    }
#define ENTRY(n) f##n,

#define X1(m, p) m(p##0) m(p##1) m(p##2) m(p##3) m(p##4) m(p##5) m(p##6) m(p##7) \
    m(p##8) m(p##9) m(p##a) m(p##b) m(p##c) m(p##d) m(p##e) m(p##f)
#define X2(m, p) X1(m, p##0) X1(m, p##1) X1(m, p##2) X1(m, p##3) X1(m, p##4) X1(m, p##5) X1(m, p##6) X1(m, p##7) \
    X1(m, p##8) X1(m, p##9) X1(m, p##a) X1(m, p##b) X1(m, p##c) X1(m, p##d) X1(m, p##e) X1(m, p##f)
#define X3(m, p) X2(m, p##0) X2(m, p##1) X2(m, p##2) X2(m, p##3) X2(m, p##4) X2(m, p##5) X2(m, p##6) X2(m, p##7) \
    X2(m, p##8) X2(m, p##9) X2(m, p##a) X2(m, p##b) X2(m, p##c) X2(m, p##d) X2(m, p##e) X2(m, p##f)

X3(FUNCTION, 0)
X3(FUNCTION, 1)

static unsigned int (*const functions[])(unsigned int) = { X3(ENTRY, 0) X3(ENTRY, 1) };

int main(void)
{
    INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_WIN95_CLASSES};
    unsigned int i, sum = 0, want = 0;
    IDXGIFactory *factory;
    WSADATA wsa;
    char path[MAX_PATH];

    if (WSAStartup(MAKEWORD(2, 2), &wsa) || FAILED(CoInitialize(NULL)) || !InitCommonControlsEx(&controls)
        || !GetSystemMetrics(SM_CXSCREEN) || !GetStockObject(BLACK_BRUSH)
        || FAILED(SHGetFolderPathA(NULL, CSIDL_APPDATA, NULL, 0, path)) || timeBeginPeriod(1)
        || FAILED(CreateDXGIFactory(&IID_IDXGIFactory, (void **)&factory))
        || FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, NULL, NULL,
                                    NULL)))
        return 1;
    for (i = 0; i < ARRAYSIZE(functions); i++)
    {
        sum = functions[i](sum);
        want += i;
    }
    return sum != want;
}
