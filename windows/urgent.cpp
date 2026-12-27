// What Windows' sockets do with urgent data (MSG_OOB) on a TCP connection, and
// after a datagram socket was disconnected with AF_UNSPEC.
//
//   urgent.exe
//
// Loopback only. Each line is a call and what it gave: the return value, or
// the error when it failed. Behind the bar is what our Wine changes assume,
// where they assume something, and DIFFERS marks a line that contradicts it.
//
// The control is a connection that carries a normal and an urgent byte. Every
// connection carries a normal byte first: macOS loses the urgent data of about
// half of the connections on which nothing was received before.
#include "measure.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>

static unsigned differences;

static std::string name_of(int error)
{
    static const std::map<int, const char *> names = {
        {0, "0"},
        {WSA_IO_PENDING, "WSA_IO_PENDING"},
        {WSAEACCES, "WSAEACCES"},
        {WSAEFAULT, "WSAEFAULT"},
        {WSAEINVAL, "WSAEINVAL"},
        {WSAEWOULDBLOCK, "WSAEWOULDBLOCK"},
        {WSAEDESTADDRREQ, "WSAEDESTADDRREQ"},
        {WSAEOPNOTSUPP, "WSAEOPNOTSUPP"},
        {WSAEAFNOSUPPORT, "WSAEAFNOSUPPORT"},
        {WSAEADDRNOTAVAIL, "WSAEADDRNOTAVAIL"},
        {WSAECONNABORTED, "WSAECONNABORTED"},
        {WSAECONNRESET, "WSAECONNRESET"},
        {WSAENOTCONN, "WSAENOTCONN"},
        {WSAESHUTDOWN, "WSAESHUTDOWN"},
        {WSAETIMEDOUT, "WSAETIMEDOUT"},
    };
    const auto it = names.find(error);
    return it == names.end() ? "error " + std::to_string(error) : it->second;
}

static std::string outcome(int ret) { return ret < 0 ? name_of(WSAGetLastError()) : std::to_string(ret); }

static void row(const std::string &what, const std::string &got, const char *assumed = nullptr)
{
    printf("  %s: %s", what.c_str(), got.c_str());
    if (assumed) printf(" | assumed %s", assumed);
    if (assumed && got != assumed) {
        printf(" DIFFERS");
        differences++;
    }
    printf("\n");
}

static sockaddr_storage loopback(int family, int *size)
{
    sockaddr_storage a{};
    a.ss_family = family;
    if (family == AF_INET) {
        reinterpret_cast<sockaddr_in *>(&a)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        *size = sizeof(sockaddr_in);
    } else {
        reinterpret_cast<sockaddr_in6 *>(&a)->sin6_addr = in6addr_loopback;
        *size = sizeof(sockaddr_in6);
    }
    return a;
}

static sockaddr *generic(sockaddr_storage *a) { return reinterpret_cast<sockaddr *>(a); }

static void set_nonblocking(SOCKET s, bool nonblocking)
{
    u_long value = nonblocking;
    ioctlsocket(s, FIONBIO, &value);
}

// Whether select() reports data to read and an exception, after at most that
// time. It returns for the first of them.
static std::string selected(SOCKET s, int milliseconds)
{
    const timeval timeout{milliseconds / 1000, milliseconds % 1000 * 1000};
    fd_set reads, excepts;
    for (fd_set *set : {&reads, &excepts}) {
        FD_ZERO(set);
        FD_SET(s, set);
    }
    const int ret = select(0, &reads, nullptr, &excepts, &timeout);
    if (ret < 0) return outcome(ret);
    std::string out = FD_ISSET(s, &reads) ? "read " : "";
    if (FD_ISSET(s, &excepts)) out += "except ";
    if (out.empty()) return "nothing";
    out.pop_back();
    return out;
}

static std::string polled(SOCKET s, int milliseconds)
{
    WSAPOLLFD fd{s, POLLRDNORM | POLLRDBAND, 0};
    const int ret = WSAPoll(&fd, 1, milliseconds);
    if (ret < 0) return outcome(ret);
    std::string out;
    if (fd.revents & POLLRDNORM) out += "normal ";
    if (fd.revents & POLLRDBAND) out += "band ";
    if (fd.revents & POLLHUP) out += "hangup ";
    if (fd.revents & POLLERR) out += "error ";
    if (out.empty()) return "nothing";
    out.pop_back();
    return out;
}

// The server is what the lines are about. The client sends.
struct Pair {
    SOCKET client, server;

    Pair()
    {
        int size;
        sockaddr_storage a = loopback(AF_INET, &size);
        const SOCKET listener = socket(AF_INET, SOCK_STREAM, 0);
        char byte;
        if (bind(listener, generic(&a), size) || getsockname(listener, generic(&a), &size) || listen(listener, 1))
            stop("no listener, %d", WSAGetLastError());
        client = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(client, generic(&a), size)) stop("connect failed, %d", WSAGetLastError());
        server = accept(listener, nullptr, nullptr);
        closesocket(listener);
        if (send(client, "n", 1, 0) != 1 || recv(server, &byte, 1, 0) != 1) stop("no data arrives");
        set_nonblocking(server, true);
    }
    ~Pair()
    {
        closesocket(client);
        closesocket(server);
    }
    void normal(int count) { send(client, "nnnn", count, 0); }
    void urgent() { send(client, "u", 1, MSG_OOB); }
    std::string read(int flags = 0)
    {
        char data[8];
        return outcome(recv(server, data, sizeof(data), flags));
    }
};

// On loopback everything has arrived by then, on Windows and in Wine.
static void settle() { Sleep(200); }

static void one_byte()
{
    printf("\none urgent byte\n");
    Pair p;
    row("select() before it, no wait", selected(p.server, 0), "nothing");
    p.urgent();
    row("select(), up to 5 s", selected(p.server, 5000), "except");
    row("select() again, no wait", selected(p.server, 0), "except");
    row("WSAPoll(), no wait", polled(p.server, 0), "band");
    row("recv()", p.read(), "WSAEWOULDBLOCK");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
    row("select() after it, no wait", selected(p.server, 0), "nothing");
    row("WSAPoll() after it, no wait", polled(p.server, 0), "nothing");
    row("recv(MSG_OOB) again", p.read(MSG_OOB), "WSAEWOULDBLOCK");
    p.urgent();
    row("select() after a second one, up to 5 s", selected(p.server, 5000), "except");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
}

static void taken_first()
{
    printf("\ntwo normal bytes and an urgent one, which is read first\n");
    Pair p;
    p.normal(2);
    p.urgent();
    settle();
    row("select(), no wait", selected(p.server, 0), "read except");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
    row("select(), no wait", selected(p.server, 0), "read");
    row("WSAPoll(), no wait", polled(p.server, 0), "normal");
    row("recv()", p.read(), "2");
    row("select(), no wait", selected(p.server, 0), "nothing");
    row("WSAPoll(), no wait", polled(p.server, 0), "nothing");
    row("select(), up to 0.5 s", selected(p.server, 500), "nothing");
    p.normal(2);
    settle();
    row("select() after two more normal ones, no wait", selected(p.server, 0), "read");
    row("recv()", p.read(), "2");
    p.urgent();
    row("select() after a second urgent one, up to 5 s", selected(p.server, 5000), "except");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
}

// The host of our Wine cannot tell the second byte from the first one here.
static void peeked()
{
    printf("\ntwo normal bytes and an urgent one, which is peeked at first\n");
    Pair p;
    p.normal(2);
    p.urgent();
    settle();
    row("recv(MSG_OOB | MSG_PEEK)", p.read(MSG_OOB | MSG_PEEK), "1");
    row("select(), no wait", selected(p.server, 0), "read except");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
    row("select(), no wait", selected(p.server, 0), "read");
    row("recv()", p.read(), "2");
}

static void second_at_the_mark()
{
    printf("\nthe same, and a second urgent byte right after the normal ones were read\n");
    Pair p;
    p.normal(2);
    p.urgent();
    settle();
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
    row("recv()", p.read(), "2");
    p.urgent();
    row("select(), up to 0.5 s", selected(p.server, 500), "except");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
}

static void data_behind()
{
    printf("\nan urgent byte and two normal ones behind it\n");
    Pair p;
    p.urgent();
    p.normal(2);
    settle();
    row("select(), no wait", selected(p.server, 0), "read except");
    row("WSAPoll(), no wait", polled(p.server, 0), "normal band");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
    row("select(), no wait", selected(p.server, 0), "read");
    row("recv()", p.read(), "2");
    row("select(), no wait", selected(p.server, 0), "nothing");
}

static void inline_data()
{
    printf("\nan urgent byte with SO_OOBINLINE\n");
    Pair p;
    const int on = 1;
    row("set SO_OOBINLINE", outcome(setsockopt(p.server, SOL_SOCKET, SO_OOBINLINE, reinterpret_cast<const char *>(&on), sizeof(on))),
        "0");
    p.urgent();
    row("select(), up to 5 s", selected(p.server, 5000), "read");
    row("WSAPoll(), no wait", polled(p.server, 0), "normal");
    row("recv(MSG_OOB)", p.read(MSG_OOB), "WSAEINVAL");
    row("recv()", p.read(), "1");
    row("select(), no wait", selected(p.server, 0), "nothing");
}

static std::string events_of(SOCKET s, WSAEVENT event, int milliseconds)
{
    WSANETWORKEVENTS events{};
    WSAWaitForMultipleEvents(1, &event, FALSE, milliseconds, FALSE);
    if (WSAEnumNetworkEvents(s, event, &events)) return outcome(-1);
    std::string out;
    if (events.lNetworkEvents & FD_READ) out += "FD_READ, ";
    if (events.lNetworkEvents & FD_OOB) out += "FD_OOB, ";
    if (events.lNetworkEvents & FD_CLOSE) out += "FD_CLOSE " + name_of(events.iErrorCode[FD_CLOSE_BIT]) + ", ";
    if (out.empty()) return "nothing";
    out.resize(out.size() - 2);
    return out;
}

static void events()
{
    const WSAEVENT event = WSACreateEvent();
    constexpr long mask = FD_READ | FD_OOB | FD_CLOSE;
    printf("\nWSAEventSelect() and urgent bytes\n");
    {
        Pair p;
        WSAEventSelect(p.server, event, mask);
        p.urgent();
        row("events of the first one", events_of(p.server, event, 5000), "FD_OOB");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
        row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
        p.urgent();
        row("events of a second one", events_of(p.server, event, 5000), "FD_OOB");
        p.normal(2);
        row("events of normal data, the byte not read", events_of(p.server, event, 5000), "FD_READ");
        row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
        row("recv()", p.read(), "2");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
    }
    printf("\nWSAEventSelect(), two normal bytes and an urgent one, which is read first\n");
    {
        Pair p;
        WSAEventSelect(p.server, event, mask);
        p.normal(2);
        row("events of the normal ones", events_of(p.server, event, 5000), "FD_READ");
        p.urgent();
        row("events of the urgent one", events_of(p.server, event, 5000), "FD_OOB");
        row("recv(MSG_OOB)", p.read(MSG_OOB), "1");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
        row("recv()", p.read(), "2");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
    }
    for (const long selected_events : {mask, static_cast<long>(FD_OOB)}) {
        printf("\nWSAEventSelect() with %s, and an urgent byte with SO_OOBINLINE\n", selected_events == mask ? "FD_OOB and FD_READ" : "FD_OOB alone");
        Pair p;
        const int on = 1;
        setsockopt(p.server, SOL_SOCKET, SO_OOBINLINE, reinterpret_cast<const char *>(&on), sizeof(on));
        WSAEventSelect(p.server, event, selected_events);
        p.urgent();
        row("events", events_of(p.server, event, 1000), selected_events == mask ? "FD_READ" : "nothing");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
        row("recv(MSG_OOB)", p.read(MSG_OOB), "WSAEINVAL");
        row("recv()", p.read(), "1");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
    }
    for (const bool reset : {false, true}) {
        printf("\nWSAEventSelect() and a peer that %s\n", reset ? "resets the connection" : "closes the connection");
        Pair p;
        WSAEventSelect(p.server, event, mask);
        if (reset) {
            const linger hard{1, 0};
            setsockopt(p.client, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char *>(&hard), sizeof(hard));
        }
        closesocket(p.client);
        p.client = INVALID_SOCKET;
        row("events", events_of(p.server, event, 5000), reset ? "FD_CLOSE WSAECONNABORTED" : "FD_CLOSE 0");
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
        row("select(), no wait", selected(p.server, 0), "read");
        row("WSAPoll(), no wait", polled(p.server, 0));
    }
    {
        printf("\nWSAEventSelect() with FD_OOB alone and a peer that resets the connection\n");
        Pair p;
        const linger hard{1, 0};
        WSAEventSelect(p.server, event, FD_OOB);
        setsockopt(p.client, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char *>(&hard), sizeof(hard));
        closesocket(p.client);
        p.client = INVALID_SOCKET;
        row("events in the 0.3 s after it", events_of(p.server, event, 300), "nothing");
    }
    WSACloseEvent(event);
}

struct Overlapped {
    OVERLAPPED overlapped{};
    char data[8]{};
    SOCKET s;

    explicit Overlapped(SOCKET s) : s(s) { overlapped.hEvent = WSACreateEvent(); }
    ~Overlapped()
    {
        if (!HasOverlappedIoCompleted(&overlapped)) {
            DWORD size, flags;
            CancelIoEx(reinterpret_cast<HANDLE>(s), &overlapped);
            WSAGetOverlappedResult(s, &overlapped, &size, TRUE, &flags);
        }
        WSACloseEvent(overlapped.hEvent);
    }
    std::string start(DWORD flags)
    {
        WSABUF buffer{sizeof(data), data};
        return outcome(WSARecv(s, &buffer, 1, nullptr, &flags, &overlapped, nullptr));
    }
    std::string end(int milliseconds)
    {
        DWORD size = 0, flags = 0;
        if (WaitForSingleObject(overlapped.hEvent, milliseconds)) return "pending";
        return WSAGetOverlappedResult(s, &overlapped, &size, FALSE, &flags) ? std::to_string(size) : outcome(-1);
    }
};

static void pending()
{
    const WSAEVENT event = WSACreateEvent();
    printf("\na pending normal WSARecv() and an urgent byte\n");
    {
        Pair p;
        Overlapped read(p.server);
        WSAEventSelect(p.server, event, FD_READ | FD_OOB | FD_CLOSE);
        row("WSARecv()", read.start(0), "WSA_IO_PENDING");
        p.urgent();
        row("events", events_of(p.server, event, 5000), "FD_OOB");
        row("its end within 0.3 s", read.end(300), "pending");
        row("select(), no wait", selected(p.server, 0), "except");
        row("recv(MSG_OOB)", p.read(MSG_OOB));
        p.normal(2);
        row("its end after two normal bytes", read.end(5000), "2");
    }
    printf("\na pending WSARecv(MSG_OOB)\n");
    {
        Pair p;
        Overlapped read(p.server);
        row("WSARecv(MSG_OOB)", read.start(MSG_OOB), "WSA_IO_PENDING");
        row("its end within 0.3 s", read.end(300), "pending");
        p.urgent();
        row("its end after an urgent byte", read.end(5000), "1");
        row("select(), no wait", selected(p.server, 0), "nothing");
    }
    printf("\nWSARecv(MSG_OOB) with the byte there\n");
    {
        Pair p;
        Overlapped read(p.server);
        p.urgent();
        settle();
        row("WSARecv(MSG_OOB)", read.start(MSG_OOB), "0");
        row("its end", read.end(5000), "1");
    }
    printf("\ntwo pending normal WSARecv() and a pending WSARecv(MSG_OOB)\n");
    {
        Pair p;
        Overlapped first(p.server), second(p.server), urgent(p.server);
        row("first WSARecv()", first.start(0), "WSA_IO_PENDING");
        row("second WSARecv()", second.start(0), "WSA_IO_PENDING");
        row("WSARecv(MSG_OOB)", urgent.start(MSG_OOB), "WSA_IO_PENDING");
        p.normal(2);
        row("end of the first after two normal bytes", first.end(5000), "2");
        row("end of the second within 0.3 s", second.end(300), "pending");
        row("end of the urgent one, no wait", urgent.end(0), "pending");
        p.urgent();
        row("end of the urgent one after an urgent byte", urgent.end(5000), "1");
        row("end of the second within 0.3 s", second.end(300), "pending");
        p.normal(3);
        row("end of the second after three normal bytes", second.end(5000), "3");
    }
    printf("\na pending WSARecv(MSG_OOB) and normal data\n");
    {
        Pair p;
        Overlapped urgent(p.server);
        row("WSARecv(MSG_OOB)", urgent.start(MSG_OOB), "WSA_IO_PENDING");
        p.normal(2);
        row("select(), up to 5 s", selected(p.server, 5000), "read");
        row("recv()", p.read(), "2");
        row("its end within 0.3 s", urgent.end(300), "pending");
        p.urgent();
        row("its end after an urgent byte", urgent.end(5000), "1");
    }
    printf("\na pending WSARecv(MSG_OOB) and a peer that closes the connection\n");
    {
        Pair p;
        Overlapped urgent(p.server);
        row("WSARecv(MSG_OOB)", urgent.start(MSG_OOB), "WSA_IO_PENDING");
        closesocket(p.client);
        p.client = INVALID_SOCKET;
        row("its end within 5 s", urgent.end(5000), "0");
    }
    printf("\ntwo pending normal WSARecv() of 8 bytes and a peer that sends 12 and closes the connection\n");
    {
        Pair p;
        Overlapped first(p.server), second(p.server);
        row("first WSARecv()", first.start(0), "WSA_IO_PENDING");
        row("second WSARecv()", second.start(0), "WSA_IO_PENDING");
        send(p.client, "nnnnnnnnnnnn", 12, 0);
        closesocket(p.client);
        p.client = INVALID_SOCKET;
        row("end of the first", first.end(5000), "8");
        row("end of the second", second.end(5000), "4");
        row("recv()", p.read(), "0");
    }
    printf("\na pending normal WSARecv() with SO_OOBINLINE\n");
    {
        Pair p;
        Overlapped read(p.server);
        const int on = 1;
        setsockopt(p.server, SOL_SOCKET, SO_OOBINLINE, reinterpret_cast<const char *>(&on), sizeof(on));
        row("WSARecv()", read.start(0), "WSA_IO_PENDING");
        row("recv(MSG_OOB)", p.read(MSG_OOB));
        p.urgent();
        row("its end after an urgent byte", read.end(5000), "1");
    }
    WSACloseEvent(event);
}

static int disconnect(SOCKET s, int size = sizeof(sockaddr_in))
{
    sockaddr_storage none{};
    none.ss_family = AF_UNSPEC;
    return connect(s, generic(&none), size);
}

static std::string peer_of(SOCKET s)
{
    sockaddr_storage a;
    int size = sizeof(a);
    return outcome(getpeername(s, generic(&a), &size));
}

static void datagrams(int family)
{
    int size, own_size = sizeof(sockaddr_storage);
    sockaddr_storage a = loopback(family, &size), own{};
    const SOCKET server = socket(family, SOCK_DGRAM, 0), s = socket(family, SOCK_DGRAM, 0);
    char data[8];
    printf("\nconnect() with AF_UNSPEC on a UDP socket, %s\n", family == AF_INET ? "IPv4" : "IPv6");
    if (bind(server, generic(&a), size) || getsockname(server, generic(&a), &size)) stop("no UDP server, %d", WSAGetLastError());
    set_nonblocking(server, true);
    row("on a socket that was never connected", outcome(disconnect(s, size)), "WSAEAFNOSUPPORT");
    row("connect()", outcome(connect(s, generic(&a), size)), "0");
    if (family == AF_INET6) {
        row("connect() with AF_UNSPEC and 16 bytes", outcome(disconnect(s)), "WSAEFAULT");
        row("getpeername()", peer_of(s), "0");
    }
    else {
        row("connect() with AF_UNSPEC and 28 bytes", outcome(disconnect(s, sizeof(sockaddr_in6))));
        row("getpeername()", peer_of(s));
        row("connect()", outcome(connect(s, generic(&a), size)), "0");
    }
    getsockname(s, generic(&own), &own_size);
    {
        Overlapped read(s);
        row("WSARecv()", read.start(0), "WSA_IO_PENDING");
        row("connect() with AF_UNSPEC", outcome(disconnect(s, size)), "0");
        row("getpeername()", peer_of(s), "WSAENOTCONN");
        row("send()", outcome(send(s, "data", 4, 0)), "WSAENOTCONN");
        row("the end of the WSARecv() within 0.3 s", read.end(300), "pending");
        sendto(server, "data", 4, 0, generic(&own), own_size);
        row("its end after a datagram", read.end(5000), "4");
    }
    row("connect() with AF_UNSPEC again", outcome(disconnect(s, size)), "WSAEAFNOSUPPORT");
    row("sendto()", outcome(sendto(s, "data", 4, 0, generic(&a), size)), "4");
    row("connect()", outcome(connect(s, generic(&a), size)), "0");
    row("getpeername()", peer_of(s), "0");
    row("send()", outcome(send(s, "data", 4, 0)), "4");
    settle();
    row("the peer's recv()", outcome(recv(server, data, sizeof(data), 0)), "4");
    row("the peer's recv() again", outcome(recv(server, data, sizeof(data), 0)), "4");
    closesocket(s);
    closesocket(server);
}

static void other_sockets()
{
    int size;
    sockaddr_storage a = loopback(AF_INET, &size);
    printf("\nconnect() with AF_UNSPEC on a raw ICMP socket\n");
    SOCKET s = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (s == INVALID_SOCKET)
        printf("  not run: socket() gives %s\n", outcome(-1).c_str());
    else {
        const char echo[8] = {8, 0, static_cast<char>(0xf7), static_cast<char>(0xfd), 0, 1, 0, 1};
        row("on a socket that was never connected", outcome(disconnect(s)), "WSAEAFNOSUPPORT");
        row("connect()", outcome(connect(s, generic(&a), size)), "0");
        row("send()", outcome(send(s, echo, sizeof(echo), 0)), "8");
        row("connect() with AF_UNSPEC", outcome(disconnect(s)), "0");
        row("getpeername()", peer_of(s), "WSAENOTCONN");
        row("send()", outcome(send(s, echo, sizeof(echo), 0)), "WSAENOTCONN");
        row("connect()", outcome(connect(s, generic(&a), size)), "0");
        row("send()", outcome(send(s, echo, sizeof(echo), 0)), "8");
        closesocket(s);
    }
    printf("\nconnect() with AF_UNSPEC on a TCP socket\n");
    s = socket(AF_INET, SOCK_STREAM, 0);
    row("on a socket that was never connected", outcome(disconnect(s)), "WSAEAFNOSUPPORT");
    closesocket(s);
}

int main()
{
    WSADATA data;
    print_windows();
    if (WSAStartup(MAKEWORD(2, 2), &data)) stop("WSAStartup failed");
    print_version("ws2_32.dll");
    {
        Pair p;
        p.normal(1);
        settle();
        const std::string normal = p.read();
        p.urgent();
        settle();
        const std::string urgent = p.read(MSG_OOB);
        if (normal != "1" || urgent != "1") {
            printf("CONTROL FAILED: recv() of a normal byte gives %s, of an urgent one %s\n", normal.c_str(), urgent.c_str());
            return CONTROL_FAILED;
        }
    }
    one_byte();
    taken_first();
    peeked();
    second_at_the_mark();
    data_behind();
    inline_data();
    events();
    pending();
    for (const int family : {AF_INET, AF_INET6}) datagrams(family);
    other_sockets();
    printf("\nlines that differ from what we assume: %u\ncontrols failed: 0\n", differences);
    return CONTROLS_HOLD;
}
