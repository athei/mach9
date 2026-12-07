/* The program bundle-wine.sh builds for each PE architecture and runs under
 * the bundled wine to check that an overlapped read completes when its
 * OVERLAPPED is not aligned. x86 code may keep an OVERLAPPED at any address,
 * in a packed structure or a byte buffer, and Windows completes the read.
 * Wine's unix side writes the status of a completed read into the
 * OVERLAPPED, and GetOverlappedResult() reads it back; on ARM64 a
 * store-release or load-acquire there faults when the four bytes of the
 * status span a 16-byte boundary, at offsets 13 to 15.
 *
 * For each offset 0 to 15 from a 64-byte boundary, the program queues an
 * overlapped ReadFile() on the server end of a named pipe and an overlapped
 * WSARecv() on an accepted loopback TCP socket, then writes 4 bytes from the
 * other end, so each read is pending and completes later. It waits for the
 * event and checks GetOverlappedResult(), GetOverlappedResultEx() with no
 * wait, or WSAGetOverlappedResult(), the status and the bytes. It prints
 * "overlapped check ok" and exits with 0. A failed check prints why and
 * exits with 1; the fault ends the process before it prints anything more. */

#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#if defined(__aarch64__) && !defined(__arm64ec__)
#define ARCH "aarch64"
#elif defined(__x86_64__)
#define ARCH "x86_64"
#elif defined(__i386__)
#define ARCH "i686"
#else
#error "unknown architecture"
#endif

#define PREFIX "wine-build smoke test: " ARCH " overlapped "

/* How long a completion may take; a clean read completes at once. */
#define WAIT_MS 1000

static char pool[256];

static void fail(const char *what, const char *where, int off, unsigned long err)
{
    printf(PREFIX "failed: %s at offset %d: %s (error %lu)\n", where, off, what, err);
    ExitProcess(1);
}

/* check_read <where> <off> <ov> <buf>: wait for the read's event and check
 * the status and the bytes the read left in the OVERLAPPED and <buf> */
static void check_read(const char *where, int off, OVERLAPPED *ov, const char *buf)
{
    DWORD wait = WaitForSingleObject(ov->hEvent, WAIT_MS);

    if (wait != WAIT_OBJECT_0) fail("the read did not complete", where, off, wait);
    if (ov->Internal) fail("the status is not STATUS_SUCCESS", where, off, (unsigned long)ov->Internal);
    if (ov->InternalHigh != 4) fail("the byte count is not 4", where, off, (unsigned long)ov->InternalHigh);
    if (memcmp(buf, "abcd", 4)) fail("the bytes are not \"abcd\"", where, off, 0);
}

static void pipe_read(int off, OVERLAPPED *ov)
{
    char name[64], buf[4] = {0};
    DWORD got = 0, written = 0;
    HANDLE server, client;

    sprintf(name, "\\\\.\\pipe\\wine-build-overlapped-%lu-%d", GetCurrentProcessId(), off);
    server = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, 1, 64, 64, 0, NULL);
    if (server == INVALID_HANDLE_VALUE) fail("CreateNamedPipe failed", "pipe", off, GetLastError());
    client = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (client == INVALID_HANDLE_VALUE) fail("CreateFile failed", "pipe", off, GetLastError());
    memset(ov, 0, sizeof(*ov));
    if (!(ov->hEvent = CreateEventA(NULL, TRUE, FALSE, NULL))) fail("CreateEvent failed", "pipe", off, GetLastError());

    if (ReadFile(server, buf, sizeof(buf), NULL, ov)) fail("ReadFile completed at once", "pipe", off, 0);
    if (GetLastError() != ERROR_IO_PENDING) fail("ReadFile failed", "pipe", off, GetLastError());
    if (!WriteFile(client, "abcd", 4, &written, NULL) || written != 4)
        fail("WriteFile failed", "pipe", off, GetLastError());
    check_read("pipe", off, ov, buf);
    if (!GetOverlappedResult(server, ov, &got, FALSE) || got != 4)
        fail("GetOverlappedResult did not return 4 bytes", "pipe", off, GetLastError());
    got = 0;
    if (!GetOverlappedResultEx(server, ov, &got, 0, FALSE) || got != 4)
        fail("GetOverlappedResultEx did not return 4 bytes", "pipe", off, GetLastError());

    CloseHandle(ov->hEvent);
    CloseHandle(client);
    CloseHandle(server);
}

static void socket_read(int off, WSAOVERLAPPED *ov)
{
    struct sockaddr_in addr = {0};
    int len = sizeof(addr);
    SOCKET listener, client, server;
    DWORD got = 0, flags = 0;
    char buf[4] = {0};
    WSABUF wsabuf = {sizeof(buf), buf};

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) fail("socket failed", "socket", off, WSAGetLastError());
    if (bind(listener, (struct sockaddr *)&addr, sizeof(addr)) || listen(listener, 1)
        || getsockname(listener, (struct sockaddr *)&addr, &len))
        fail("the listening socket failed", "socket", off, WSAGetLastError());
    client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET || connect(client, (struct sockaddr *)&addr, sizeof(addr)))
        fail("connect failed", "socket", off, WSAGetLastError());
    server = accept(listener, NULL, NULL);
    if (server == INVALID_SOCKET) fail("accept failed", "socket", off, WSAGetLastError());
    memset(ov, 0, sizeof(*ov));
    if (!(ov->hEvent = WSACreateEvent())) fail("WSACreateEvent failed", "socket", off, WSAGetLastError());

    if (!WSARecv(server, &wsabuf, 1, NULL, &flags, ov, NULL)) fail("WSARecv completed at once", "socket", off, 0);
    if (WSAGetLastError() != WSA_IO_PENDING) fail("WSARecv failed", "socket", off, WSAGetLastError());
    if (send(client, "abcd", 4, 0) != 4) fail("send failed", "socket", off, WSAGetLastError());
    check_read("socket", off, (OVERLAPPED *)ov, buf);
    if (!WSAGetOverlappedResult(server, ov, &got, FALSE, &flags) || got != 4)
        fail("WSAGetOverlappedResult did not return 4 bytes", "socket", off, WSAGetLastError());

    WSACloseEvent(ov->hEvent);
    closesocket(server);
    closesocket(client);
    closesocket(listener);
}

int main(void)
{
    char *base = (char *)(((ULONG_PTR)pool + 63) & ~(ULONG_PTR)63);
    WSADATA wsa;
    int off;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) fail("WSAStartup failed", "socket", 0, 0);
    for (off = 0; off < 16; off++)
    {
        pipe_read(off, (OVERLAPPED *)(base + off));
        socket_read(off, (WSAOVERLAPPED *)(base + off));
        printf(PREFIX "offset %d (%p) ok\n", off, (void *)(base + off));
    }
    WSACleanup();
    printf(PREFIX "check ok\n");
    return 0;
}
