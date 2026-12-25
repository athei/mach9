// What Windows' sockets do after a connect() that was refused, on a TCP
// socket that was never connected, and with options.
//
//   sockets.exe
//
// Loopback only. Each line is a call and what it gave: the return value, or
// the error when it failed. Behind the bar is what our Wine changes assume,
// where they assume something, and DIFFERS marks a line that contradicts it.
//
// The control is a plain connection that carries four bytes each way.
#include "measure.hpp"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

static unsigned differences;

static std::string name_of(int error)
{
    static const std::map<int, const char *> names = {
        {0, "0"},
        {WSA_IO_PENDING, "WSA_IO_PENDING"},
        {WSA_IO_INCOMPLETE, "WSA_IO_INCOMPLETE"},
        {ERROR_CONNECTION_REFUSED, "ERROR_CONNECTION_REFUSED"},
        {WSAEINVAL, "WSAEINVAL"},
        {WSAEWOULDBLOCK, "WSAEWOULDBLOCK"},
        {WSAEALREADY, "WSAEALREADY"},
        {WSAENOPROTOOPT, "WSAENOPROTOOPT"},
        {WSAEADDRINUSE, "WSAEADDRINUSE"},
        {WSAECONNABORTED, "WSAECONNABORTED"},
        {WSAECONNRESET, "WSAECONNRESET"},
        {WSAEISCONN, "WSAEISCONN"},
        {WSAENOTCONN, "WSAENOTCONN"},
        {WSAESHUTDOWN, "WSAESHUTDOWN"},
        {WSAETIMEDOUT, "WSAETIMEDOUT"},
        {WSAECONNREFUSED, "WSAECONNREFUSED"},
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

// The outcome of a call that may block, which is given five seconds. A call
// that not even closesocket() ends keeps its thread, so it must not use
// anything of the caller's stack.
static std::string timed(SOCKET s, std::function<int()> call)
{
    struct State {
        std::string text;
        std::atomic<bool> done{false};
    };
    const auto state = std::make_shared<State>();
    std::thread thread([state, call] {
        state->text = outcome(call());
        state->done = true;
    });
    for (int i = 0; i < 500 && !state->done; i++) Sleep(10);
    const bool blocked = !state->done;
    if (blocked) closesocket(s);
    for (int i = 0; i < 100 && !state->done; i++) Sleep(10);
    if (!state->done) {
        thread.detach();
        return "blocks, also after closesocket()";
    }
    thread.join();
    return blocked ? "blocks" : state->text;
}

static int receive(SOCKET s)
{
    static char data[4];
    return recv(s, data, sizeof(data), 0);
}

struct Address {
    sockaddr_storage storage{};
    int size = 0;

    const sockaddr *get() const { return reinterpret_cast<const sockaddr *>(&storage); }
    USHORT port() const { return ntohs(reinterpret_cast<const sockaddr_in *>(&storage)->sin_port); }
};

static Address loopback(int family)
{
    Address a;
    a.storage.ss_family = family;
    if (family == AF_INET) {
        reinterpret_cast<sockaddr_in *>(&a.storage)->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.size = sizeof(sockaddr_in);
    } else {
        reinterpret_cast<sockaddr_in6 *>(&a.storage)->sin6_addr = in6addr_loopback;
        a.size = sizeof(sockaddr_in6);
    }
    return a;
}

static Address bind_loopback(SOCKET s, int family)
{
    Address a = loopback(family);
    if (bind(s, a.get(), a.size)) stop("bind to loopback failed, %d", WSAGetLastError());
    a.size = sizeof(a.storage);
    getsockname(s, reinterpret_cast<sockaddr *>(&a.storage), &a.size);
    return a;
}

static SOCKET tcp(int family, bool blocking)
{
    const SOCKET s = socket(family, SOCK_STREAM, 0);
    u_long nonblocking = !blocking;
    if (s == INVALID_SOCKET) stop("no TCP socket, %d", WSAGetLastError());
    ioctlsocket(s, FIONBIO, &nonblocking);
    return s;
}

// A port that refuses, as no socket has it. A socket that is bound and does not
// listen is no substitute: macOS drops the connect, which then times out. The
// port is below those that Windows and macOS give out, so no other socket here
// gets it.
struct Refusing {
    Address address;

    explicit Refusing(int family) : address(loopback(family))
    {
        for (USHORT port = 40000; port < 41000; port++) {
            const SOCKET s = tcp(family, true);
            reinterpret_cast<sockaddr_in *>(&address.storage)->sin_port = htons(port);
            const bool free = !bind(s, address.get(), address.size);
            closesocket(s);
            if (free) return;
        }
        stop("no free port to refuse on");
    }
};

struct Listener {
    SOCKET s;
    Address address;

    explicit Listener(int family) : s(tcp(family, false)), address(bind_loopback(s, family))
    {
        if (listen(s, 5)) stop("listen failed, %d", WSAGetLastError());
    }
    ~Listener() { closesocket(s); }

    // The accepted socket, blocking, or INVALID_SOCKET after five seconds.
    SOCKET accept_one(Address *peer = nullptr, int seconds = 5)
    {
        const timeval timeout{seconds, 0};
        fd_set reads;
        Address ignored;
        Address &from = peer ? *peer : ignored;
        u_long blocking = 0;
        FD_ZERO(&reads);
        FD_SET(s, &reads);
        from.size = sizeof(from.storage);
        if (select(0, &reads, nullptr, nullptr, &timeout) != 1) return INVALID_SOCKET;
        const SOCKET accepted = accept(s, reinterpret_cast<sockaddr *>(&from.storage), &from.size);
        ioctlsocket(accepted, FIONBIO, &blocking);
        return accepted;
    }
};

static std::string selected(SOCKET s, int seconds)
{
    const timeval timeout{seconds, 0};
    fd_set reads, writes, excepts;
    for (fd_set *set : {&reads, &writes, &excepts}) {
        FD_ZERO(set);
        FD_SET(s, set);
    }
    const int ret = select(0, &reads, &writes, &excepts, &timeout);
    if (ret < 0) return outcome(ret);
    std::string out = FD_ISSET(s, &reads) ? "read " : "";
    if (FD_ISSET(s, &writes)) out += "write ";
    if (FD_ISSET(s, &excepts)) out += "except ";
    if (out.empty()) return "nothing";
    out.pop_back();
    return out;
}

// Waits for data or the peer's end. selected() does not: a connected socket is
// always ready to write.
static bool readable(SOCKET s, int seconds)
{
    const timeval timeout{seconds, 0};
    fd_set reads;
    FD_ZERO(&reads);
    FD_SET(s, &reads);
    return select(0, &reads, nullptr, nullptr, &timeout) == 1;
}

static std::string socket_error(SOCKET s)
{
    int error = 0, size = sizeof(error);
    const int ret = getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&error), &size);
    return ret ? outcome(ret) : name_of(error);
}

// An overlapped send or receive: the call, its event, and its end.
struct Overlapped {
    SOCKET s;
    bool sends;
    ULONG size;
    OVERLAPPED ov{};
    char data[8]{'d', 'a', 't', 'a'};

    Overlapped(SOCKET s, bool sends, ULONG size = 4) : s(s), sends(sends), size(size)
    {
        ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    }
    ~Overlapped() { CloseHandle(ov.hEvent); }
    Overlapped(const Overlapped &) = delete;

    std::string start()
    {
        WSABUF buffer{size, data};
        DWORD done = 0, flags = 0;
        const int ret = sends ? WSASend(s, &buffer, 1, &done, 0, &ov, nullptr)
                              : WSARecv(s, &buffer, 1, &done, &flags, &ov, nullptr);
        const std::string text = outcome(ret);
        return text + (WaitForSingleObject(ov.hEvent, 0) ? ", event not set" : ", event set");
    }

    std::string end()
    {
        DWORD done = 0, flags = 0;
        if (WaitForSingleObject(ov.hEvent, 5000)) {
            CancelIo(reinterpret_cast<HANDLE>(s));
            WaitForSingleObject(ov.hEvent, 5000);
            return "does not end";
        }
        return WSAGetOverlappedResult(s, &ov, &done, FALSE, &flags) ? std::to_string(done) : outcome(-1);
    }

    // The start, and the end of a call that did not fail. The system writes
    // into this object until the end.
    std::string both()
    {
        const std::string started = start();
        return started.rfind("WSA_IO_PENDING", 0) ? started : started + ", its end " + end();
    }
};

static const char *family_name(int family) { return family == AF_INET ? "IPv4" : "IPv6"; }

static void transfers(SOCKET s)
{
    row("send()", timed(s, [s] { return send(s, "data", 4, 0); }), "WSAENOTCONN");
    row("recv()", timed(s, [s] { return receive(s); }), "WSAENOTCONN");
    row("WSASend() overlapped", Overlapped(s, true).both(), "WSAENOTCONN, event not set");
    row("WSARecv() overlapped", Overlapped(s, false).both(), "WSAENOTCONN, event not set");
}

static void unconnected(int family, bool blocking)
{
    const Refusing closed(family);
    const char *const mode = blocking ? "blocking" : "non-blocking";

    printf("\n%s, %s, never connected\n", family_name(family), mode);
    SOCKET s = tcp(family, blocking);
    row("select(), no wait", selected(s, 0));
    row("SO_ERROR", socket_error(s), "0");
    transfers(s);
    closesocket(s);

    printf("\n%s, %s, after a refused connect()\n", family_name(family), mode);
    s = tcp(family, blocking);
    row("connect()", outcome(connect(s, closed.address.get(), closed.address.size)),
        blocking ? "WSAECONNREFUSED" : "WSAEWOULDBLOCK");
    if (blocking) {
        row("select(), no wait", selected(s, 0));
        row("SO_ERROR", socket_error(s));
        row("SO_ERROR again", socket_error(s));
    } else {
        row("select(), up to 10 s", selected(s, 10), "except");
        row("select() again, no wait", selected(s, 0), "except");
        row("SO_ERROR", socket_error(s), "WSAECONNREFUSED");
        row("SO_ERROR again", socket_error(s), "WSAECONNREFUSED");
        row("select() after SO_ERROR, no wait", selected(s, 0), "except");
    }
    transfers(s);
    closesocket(s);
}

struct Option {
    const char *name;
    int level, option, value;
};

static std::string read_option(SOCKET s, const Option &o)
{
    int value = 0, size = sizeof(value);
    const int ret = getsockopt(s, o.level, o.option, reinterpret_cast<char *>(&value), &size);
    return ret ? outcome(ret) : std::to_string(value);
}

static int set_option(SOCKET s, const Option &o)
{
    return setsockopt(s, o.level, o.option, reinterpret_cast<const char *>(&o.value), sizeof(o.value));
}

static void retry(int family)
{
    static const Option ipv4[] = {{"SO_KEEPALIVE", SOL_SOCKET, SO_KEEPALIVE, 1},
                                  {"TCP_KEEPALIVE", IPPROTO_TCP, TCP_KEEPALIVE, 77},
                                  {"TCP_NODELAY", IPPROTO_TCP, TCP_NODELAY, 1},
                                  {"IP_TTL", IPPROTO_IP, IP_TTL, 33},
                                  {"IP_DONTFRAGMENT", IPPROTO_IP, IP_DONTFRAGMENT, 1},
                                  {"SO_OOBINLINE", SOL_SOCKET, SO_OOBINLINE, 1}};
    static const Option ipv6[] = {{"SO_KEEPALIVE", SOL_SOCKET, SO_KEEPALIVE, 1},
                                  {"TCP_KEEPALIVE", IPPROTO_TCP, TCP_KEEPALIVE, 77},
                                  {"TCP_NODELAY", IPPROTO_TCP, TCP_NODELAY, 1},
                                  {"IPV6_UNICAST_HOPS", IPPROTO_IPV6, IPV6_UNICAST_HOPS, 33},
                                  {"IPV6_V6ONLY", IPPROTO_IPV6, IPV6_V6ONLY, 0},
                                  {"SO_OOBINLINE", SOL_SOCKET, SO_OOBINLINE, 1}};
    static const Option untouched[] = {{"SO_RCVBUF", SOL_SOCKET, SO_RCVBUF, 0},
                                       {"SO_SNDBUF", SOL_SOCKET, SO_SNDBUF, 0}};
    const auto &options = family == AF_INET ? ipv4 : ipv6;
    const Refusing closed(family);
    Listener listener(family);
    Address seen;

    printf("\n%s, non-blocking, a second connect() after a refused one\n", family_name(family));
    const SOCKET s = tcp(family, false);
    // One half is set before the failure and the other after it. IPV6_V6ONLY
    // is among the first, as it has to be set before bind().
    for (int i = 0; i < 6; i += 2) row(std::string("set ") + options[i].name, outcome(set_option(s, options[i])), "0");
    const Address own = bind_loopback(s, family);
    std::vector<std::string> before;
    for (const Option &o : untouched) before.push_back(read_option(s, o));
    connect(s, closed.address.get(), closed.address.size);
    row("select(), up to 10 s", selected(s, 10), "except");
    for (int i = 0; i < 6; i += 2)
        row(std::string(options[i].name) + " after the failure", read_option(s, options[i]),
            std::to_string(options[i].value).c_str());
    for (int i = 1; i < 6; i += 2)
        row(std::string("set ") + options[i].name + " after the failure", outcome(set_option(s, options[i])), "0");
    row("connect() to a listener", outcome(connect(s, listener.address.get(), listener.address.size)),
        "WSAEWOULDBLOCK");
    row("SO_ERROR right after it", socket_error(s));
    row("select(), up to 10 s", selected(s, 10), "write");
    row("SO_ERROR", socket_error(s), "0");
    const SOCKET peer = listener.accept_one(&seen);
    row("the listener accepts it", peer == INVALID_SOCKET ? "no" : "yes", "yes");
    if (peer != INVALID_SOCKET) {
        row("its port is the one bound before the failure", seen.port() == own.port() ? "yes" : "no", "yes");
        for (const Option &o : options)
            row(std::string(o.name) + " after the retry", read_option(s, o), std::to_string(o.value).c_str());
        for (size_t i = 0; i < before.size(); i++)
            row(std::string(untouched[i].name) + " as before the failure",
                read_option(s, untouched[i]) == before[i] ? "yes" : "no", "yes");
        row("send()", outcome(send(s, "data", 4, 0)), "4");
        row("the peer's recv()", timed(peer, [peer] { return receive(peer); }), "4");
        closesocket(peer);
    }
    closesocket(s);
}

static void listen_after(int family)
{
    const Refusing closed(family);
    printf("\n%s, listen() after a refused connect()\n", family_name(family));
    const SOCKET s = tcp(family, false), client = tcp(family, false);
    const Address own = bind_loopback(s, family);
    connect(s, closed.address.get(), closed.address.size);
    row("select(), up to 10 s", selected(s, 10), "except");
    row("listen()", outcome(listen(s, 1)), "0");
    connect(client, own.get(), own.size);
    row("a client's select(), up to 10 s", selected(client, 10), "write");
    closesocket(client);
    closesocket(s);
}

static void duplicated()
{
    const Refusing closed(AF_INET);
    Listener listener(AF_INET);
    WSAPROTOCOL_INFOW info;
    const Option nodelay{"TCP_NODELAY", IPPROTO_TCP, TCP_NODELAY, 1};

    printf("\na WSADuplicateSocket() handle of a socket whose connect() was refused\n");
    const SOCKET s = tcp(AF_INET, false);
    row("WSADuplicateSocket()", outcome(WSADuplicateSocketW(s, GetCurrentProcessId(), &info)), "0");
    const SOCKET copy = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &info, 0,
                                   WSA_FLAG_OVERLAPPED);
    connect(s, closed.address.get(), closed.address.size);
    row("select(), up to 10 s", selected(s, 10), "except");
    row("set TCP_NODELAY on the copy", outcome(set_option(copy, nodelay)), "0");
    connect(s, listener.address.get(), listener.address.size);
    row("select() after a retry, up to 10 s", selected(s, 10), "write");
    row("TCP_NODELAY of the socket", read_option(s, nodelay), "1");
    row("send() on the copy", outcome(send(copy, "data", 4, 0)), "4");
    const SOCKET peer = listener.accept_one();
    row("the peer's recv()",
        peer == INVALID_SOCKET ? "no peer" : timed(peer, [peer] { return receive(peer); }), "4");
    closesocket(peer);
    closesocket(copy);
    closesocket(s);
}

static void connect_ex()
{
    const Refusing closed(AF_INET);
    Listener listener(AF_INET);
    GUID guid = WSAID_CONNECTEX;
    LPFN_CONNECTEX connect_ex = nullptr;
    DWORD done = 0;

    auto start = [&](SOCKET s, const Address &to, OVERLAPPED *ov, const char *data) {
        const BOOL ok = connect_ex(s, to.get(), to.size, const_cast<char *>(data), data ? 4 : 0, &done, ov);
        return ok ? "TRUE" : outcome(-1);
    };
    auto end = [&](SOCKET s, OVERLAPPED *ov) -> std::string {
        if (WaitForSingleObject(ov->hEvent, 10000)) return "does not end";
        if (GetOverlappedResult(reinterpret_cast<HANDLE>(s), ov, &done, FALSE)) return std::to_string(done);
        return name_of(GetLastError());
    };
    for (const bool plain : {false, true}) {
        OVERLAPPED ov{};
        ov.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        printf("\nConnectEx() refused, then %s\n", plain ? "connect()" : "ConnectEx() with 4 bytes");
        const SOCKET s = tcp(AF_INET, false);
        bind_loopback(s, AF_INET);
        if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &guid, sizeof(guid), &connect_ex, sizeof(connect_ex),
                     &done, nullptr, nullptr))
            stop("no ConnectEx, %d", WSAGetLastError());
        row("ConnectEx()", start(s, closed.address, &ov, nullptr), "WSA_IO_PENDING");
        row("its end", end(s, &ov), "ERROR_CONNECTION_REFUSED");
        if (plain) {
            row("connect()", outcome(connect(s, listener.address.get(), listener.address.size)));
            row("select(), up to 10 s", selected(s, 10));
        } else {
            ResetEvent(ov.hEvent);
            row("ConnectEx()", start(s, listener.address, &ov, "data"), "WSA_IO_PENDING");
            row("its end", end(s, &ov), "4");
        }
        const SOCKET peer = listener.accept_one(nullptr, 2);
        row("the listener accepts it", peer == INVALID_SOCKET ? "no" : "yes", plain ? nullptr : "yes");
        closesocket(peer);
        closesocket(s);
        CloseHandle(ov.hEvent);
    }
}

static std::string events_of(SOCKET s, WSAEVENT event)
{
    WSANETWORKEVENTS events{};
    if (WSAWaitForMultipleEvents(1, &event, FALSE, 5000, FALSE) != WSA_WAIT_EVENT_0) return "none";
    // Events that follow at once belong to the same step.
    Sleep(200);
    WSAEnumNetworkEvents(s, event, &events);
    std::string out;
    if (events.lNetworkEvents & FD_CONNECT) out += "FD_CONNECT " + name_of(events.iErrorCode[FD_CONNECT_BIT]) + ", ";
    if (events.lNetworkEvents & FD_WRITE) out += "FD_WRITE, ";
    if (events.lNetworkEvents & FD_READ) out += "FD_READ, ";
    if (events.lNetworkEvents & FD_CLOSE) out += "FD_CLOSE, ";
    return out.empty() ? "none" : out.substr(0, out.size() - 2);
}

static void event_select()
{
    const Refusing closed(AF_INET);
    Listener listener(AF_INET);
    const WSAEVENT event = WSACreateEvent();
    printf("\nWSAEventSelect(), called once, across a refused connect() and a retry\n");
    const SOCKET s = tcp(AF_INET, false);
    WSAEventSelect(s, event, FD_CONNECT | FD_WRITE | FD_READ | FD_CLOSE);
    connect(s, closed.address.get(), closed.address.size);
    row("events of the refused one", events_of(s, event), "FD_CONNECT WSAECONNREFUSED");
    connect(s, listener.address.get(), listener.address.size);
    row("events of the retry", events_of(s, event), "FD_CONNECT 0, FD_WRITE");
    const SOCKET peer = listener.accept_one();
    send(peer, "data", 4, 0);
    row("events of data", events_of(s, event), "FD_READ");
    closesocket(peer);
    closesocket(s);
    WSACloseEvent(event);
}

static void in_progress()
{
    const Refusing closed(AF_INET);
    char data[4]{};
    // The call comes right after connect(), before the refusal, which
    // Windows reports after its retries. The connect was in progress during
    // the call when connect() gives WSAEWOULDBLOCK, select() reports nothing
    // right before and after the call, and except later. A select() that
    // reports nothing is not enough: so does a socket that never connected.
    // SO_ERROR is not read, as it could change the state.
    auto connecting = [&](const char *what, std::function<std::string(SOCKET)> call) {
        const SOCKET s = tcp(AF_INET, false);
        const std::string connected = outcome(connect(s, closed.address.get(), closed.address.size));
        const std::string before = selected(s, 0), got = call(s), after = selected(s, 0);
        row(what, got);
        row("  its connect(), select() before, after, and within 10 s",
            connected + ", " + before + ", " + after + ", " + selected(s, 10), "WSAEWOULDBLOCK, nothing, nothing, except");
        closesocket(s);
    };
    printf("\nright after a non-blocking connect() that will be refused\n");
    connecting("send()", [](SOCKET s) { return outcome(send(s, "data", 4, 0)); });
    connecting("recv()", [&](SOCKET s) { return outcome(recv(s, data, 4, 0)); });
    for (const bool sends : {true, false})
        connecting(sends ? "WSASend() overlapped" : "WSARecv() overlapped",
                   [&](SOCKET s) { return Overlapped(s, sends).both(); });
}

static void shared_port()
{
    const Refusing closed(AF_INET);
    const Option reuse{"SO_REUSEADDR", SOL_SOCKET, SO_REUSEADDR, 1};
    for (const bool listener_first : {true, false}) {
        Listener other(AF_INET);
        Address seen;
        const SOCKET listener = tcp(AF_INET, false), refused = tcp(AF_INET, false), client = tcp(AF_INET, false);
        printf("\na refused connect() of a socket that shares its port with a listener, the %s bound first\n",
               listener_first ? "listener" : "refused one");
        set_option(listener, reuse);
        set_option(refused, reuse);
        const Address address = bind_loopback(listener_first ? listener : refused, AF_INET);
        row("bind() of the second",
            outcome(bind(listener_first ? refused : listener, address.get(), address.size)), "0");
        row("listen()", outcome(listen(listener, 5)), "0");
        connect(refused, closed.address.get(), closed.address.size);
        row("the refused one's select(), up to 10 s", selected(refused, 10), "except");
        connect(client, address.get(), address.size);
        row("a client's select(), up to 10 s", selected(client, 10), "write");
        row("the listener's select(), up to 5 s", selected(listener, 5), "read");
        connect(refused, other.address.get(), other.address.size);
        row("the refused one's select() after a retry elsewhere", selected(refused, 10), "write");
        const SOCKET peer = other.accept_one(&seen);
        row("its port is the shared one", peer != INVALID_SOCKET && seen.port() == address.port() ? "yes" : "no", "yes");
        closesocket(peer);
        closesocket(client);
        closesocket(refused);
        closesocket(listener);
    }
}

static void unbound_listen()
{
    const Refusing closed(AF_INET);
    Address name, target = loopback(AF_INET);
    printf("\nlisten() after a refused connect() of a socket that was never bound\n");
    const SOCKET s = tcp(AF_INET, false), client = tcp(AF_INET, false);
    connect(s, closed.address.get(), closed.address.size);
    row("select(), up to 10 s", selected(s, 10), "except");
    name.size = sizeof(name.storage);
    row("getsockname()", outcome(getsockname(s, reinterpret_cast<sockaddr *>(&name.storage), &name.size)), "0");
    row("it has a port", name.port() ? "yes" : "no", "yes");
    row("listen()", outcome(listen(s, 1)), "0");
    reinterpret_cast<sockaddr_in *>(&target.storage)->sin_port = htons(name.port());
    connect(client, target.get(), target.size);
    row("a client's select() at that port of 127.0.0.1, up to 10 s", selected(client, 10), "write");
    closesocket(client);
    closesocket(s);
}

// An overlapped receive on a socket that connects after a refusal, and on one
// that was never refused.
static void receive_after_retry(bool refused)
{
    enum { BEFORE, DATA_THERE, DATA_LATER };
    static const char *const forms[] = {"started before the connect()", "started after it, with the data there",
                                        "started after it, before the data"};
    for (const int form : {BEFORE, DATA_THERE, DATA_LATER}) {
        const Refusing closed(AF_INET);
        Listener listener(AF_INET);
        printf("\nWSARecv() %s, %s\n", forms[form],
               refused ? "on a socket whose first connect() was refused" : "on a new socket");
        const SOCKET s = tcp(AF_INET, false);
        if (refused) {
            connect(s, closed.address.get(), closed.address.size);
            row("select(), up to 10 s", selected(s, 10), "except");
        }
        if (form == BEFORE) row("WSARecv()", Overlapped(s, false).both(), "WSAENOTCONN, event not set");
        connect(s, listener.address.get(), listener.address.size);
        row("select() after the connect(), up to 10 s", selected(s, 10), "write");
        const SOCKET peer = listener.accept_one();
        if (peer == INVALID_SOCKET) {
            row("the listener accepts it", "no", "yes");
        } else {
            Overlapped call(s, false);
            if (form == DATA_LATER) {
                const std::string started = call.start();
                row("WSARecv()", started, "WSA_IO_PENDING, event not set");
                send(peer, "pong", 4, 0);
                row("its end after the peer's send()", call.end(), "4");
            } else {
                send(peer, "pong", 4, 0);
                row("data arrives", readable(s, 5) ? "yes" : "no", "yes");
                const std::string started = call.start();
                row("WSARecv() with data there", started, "0, event set");
                row("its end", call.end(), "4");
            }
            row("the bytes are right", memcmp(call.data, "pong", 4) ? "no" : "yes", "yes");
            closesocket(peer);
        }
        closesocket(s);
    }
}

// The bytes that a socket receives until the peer's end, by recv() or by
// overlapped calls.
static std::string received(SOCKET s, bool overlapped)
{
    std::string all;
    while (all.size() < 8) {
        char data[8];
        int ret = -1;
        if (overlapped) {
            Overlapped call(s, false, sizeof(data));
            call.start();
            const std::string end = call.end();
            if (end.find_first_not_of("0123456789") == std::string::npos) ret = std::stoi(end);
            memcpy(data, call.data, sizeof(data));
        } else if (readable(s, 5)) {
            ret = recv(s, data, sizeof(data), 0);
        }
        if (ret < 0) return all + " and no end";
        if (!ret) break;
        all.append(data, ret);
    }
    return all;
}

static void closing_peer(bool refused, bool overlapped)
{
    // Windows takes two seconds to report a refusal, so all sockets get theirs
    // at the same time.
    const unsigned rounds = refused ? 100 : 1000;
    const Refusing closed(AF_INET);
    Listener listener(AF_INET);
    unsigned refusals = 0, excepts = 0, silent = 0, whole = 0, tried = 0;
    printf("\na peer that sends 5 bytes and closes at once, %s by %s, %u times\n",
           refused ? "after a refused connect()," : "on a new socket,", overlapped ? "WSARecv()" : "recv()", rounds);
    std::vector<SOCKET> sockets;
    for (unsigned i = 0; i < rounds; i++) {
        sockets.push_back(tcp(AF_INET, false));
        if (refused) connect(sockets.back(), closed.address.get(), closed.address.size);
    }
    if (refused) {
        for (const SOCKET s : sockets) refusals += selected(s, 10) == "except";
        row("refused", std::to_string(refusals), std::to_string(rounds).c_str());
    }
    std::thread server([&] {
        for (unsigned i = 0; i < rounds; i++) {
            const SOCKET peer = listener.accept_one();
            if (peer == INVALID_SOCKET) return;
            send(peer, "hello", 5, 0);
            closesocket(peer);
        }
    });
    Tally others;
    for (const SOCKET s : sockets) {
        // Each failure can take five seconds, so three are enough.
        if (tried - whole < 3) {
            connect(s, listener.address.get(), listener.address.size);
            const std::string state = selected(s, 5);
            excepts += state.find("except") != std::string::npos;
            silent += state == "nothing";
            const std::string got = received(s, overlapped);
            whole += got == "hello";
            if (got != "hello") others.add("'" + got + "'");
            tried++;
        }
        closesocket(s);
    }
    server.join();
    row("select() reports except", std::to_string(excepts), "0");
    row("select() reports nothing in 5 s", std::to_string(silent), "0");
    row("the 5 bytes and the end arrive", std::to_string(whole) + " of " + std::to_string(tried),
        (std::to_string(rounds) + " of " + std::to_string(rounds)).c_str());
    if (!others.counts.empty()) row("other results", others.text());
}

static void two_listeners()
{
    for (const bool second_listens : {true, false}) {
        const SOCKET first = tcp(AF_INET, false), second = tcp(AF_INET, false);
        const Option reuse{"SO_REUSEADDR", SOL_SOCKET, SO_REUSEADDR, 1};
        printf("\ntwo sockets with SO_REUSEADDR on one address, the second %s\n",
               second_listens ? "listens too" : "does not listen");
        set_option(first, reuse);
        set_option(second, reuse);
        const Address address = bind_loopback(first, AF_INET);
        row("listen() of the first", outcome(listen(first, 5)), "0");
        row("bind() of the second", outcome(bind(second, address.get(), address.size)), "0");
        if (second_listens) row("listen() of the second", outcome(listen(second, 5)), "0");
        unsigned to_first = 0, to_second = 0, refused = 0;
        for (int i = 0; i < 4; i++) {
            const SOCKET client = tcp(AF_INET, false);
            connect(client, address.get(), address.size);
            const bool connected = selected(client, 10) == "write";
            Sleep(50);
            SOCKET accepted = accept(first, nullptr, nullptr);
            if (accepted != INVALID_SOCKET)
                to_first++;
            else if (second_listens && (accepted = accept(second, nullptr, nullptr)) != INVALID_SOCKET)
                to_second++;
            refused += !connected;
            closesocket(accepted);
            closesocket(client);
        }
        row("of 4 connections",
            std::to_string(to_first) + " to the first, " + std::to_string(to_second) + " to the second, " +
                std::to_string(refused) + " refused",
            "4 to the first, 0 to the second, 0 refused");
        closesocket(second);
        closesocket(first);
    }
}

static void booleans()
{
    static const struct {
        Option option;
        int family, type;
        const char *one, *two;
    } rows[] = {
        {{"SO_BROADCAST", SOL_SOCKET, SO_BROADCAST, 0}, AF_INET, SOCK_DGRAM, "1, size 4", "1, size 4"},
        {{"SO_KEEPALIVE", SOL_SOCKET, SO_KEEPALIVE, 0}, AF_INET, SOCK_STREAM, "1, size 1", "1, size 1"},
        {{"SO_OOBINLINE", SOL_SOCKET, SO_OOBINLINE, 0}, AF_INET, SOCK_STREAM, "1, size 4", "1, size 4"},
        {{"TCP_NODELAY", IPPROTO_TCP, TCP_NODELAY, 0}, AF_INET, SOCK_STREAM, "1, size 1", "1, size 1"},
        {{"SO_REUSEADDR", SOL_SOCKET, SO_REUSEADDR, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"SO_EXCLUSIVEADDRUSE", SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"SO_DONTLINGER", SOL_SOCKET, SO_DONTLINGER, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"SO_DEBUG", SOL_SOCKET, SO_DEBUG, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"SO_DONTROUTE", SOL_SOCKET, SO_DONTROUTE, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"IP_DONTFRAGMENT", IPPROTO_IP, IP_DONTFRAGMENT, 0}, AF_INET, SOCK_STREAM, nullptr, nullptr},
        {{"IP_MULTICAST_LOOP", IPPROTO_IP, IP_MULTICAST_LOOP, 0}, AF_INET, SOCK_DGRAM, nullptr, nullptr},
        {{"IP_PKTINFO", IPPROTO_IP, IP_PKTINFO, 0}, AF_INET, SOCK_DGRAM, nullptr, nullptr},
        {{"IPV6_V6ONLY", IPPROTO_IPV6, IPV6_V6ONLY, 0}, AF_INET6, SOCK_STREAM, nullptr, nullptr},
    };
    printf("\nboolean options, read into 4 bytes of 0xcc\n");
    for (const auto &r : rows)
        for (const int value : {1, 2}) {
            const SOCKET s = socket(r.family, r.type, 0);
            unsigned char data[4]{0xcc, 0xcc, 0xcc, 0xcc};
            int size = sizeof(data);
            std::string text;
            Option option = r.option;
            option.value = value;
            if (set_option(s, option))
                text = "set gives " + outcome(-1);
            else if (getsockopt(s, option.level, option.option, reinterpret_cast<char *>(data), &size))
                text = "get gives " + outcome(-1);
            else {
                unsigned got = 0;
                for (int i = size < 4 ? size : 4; i-- > 0;) got = got << 8 | data[i];
                text = std::to_string(got) + ", size " + std::to_string(size);
                for (int i = size; i < 4; i++)
                    if (data[i] != 0xcc) text += ", byte " + std::to_string(i) + " is " + std::to_string(data[i]);
            }
            row(std::string(option.name) + " set to " + std::to_string(value), text, value == 1 ? r.one : r.two);
            closesocket(s);
        }
}

static bool plain_connection(int family)
{
    Listener listener(family);
    char data[8]{};
    const SOCKET s = tcp(family, false);
    connect(s, listener.address.get(), listener.address.size);
    const SOCKET peer = listener.accept_one();
    if (peer == INVALID_SOCKET || selected(s, 10) != "write") return false;
    const bool there = send(s, "ping", 4, 0) == 4 && recv(peer, data, 4, 0) == 4 && !memcmp(data, "ping", 4);
    const bool back = send(peer, "pong", 4, 0) == 4 && readable(s, 5) && recv(s, data, 4, 0) == 4 &&
                      !memcmp(data, "pong", 4);
    closesocket(peer);
    closesocket(s);
    return there && back;
}

int main()
{
    WSADATA data;
    print_windows();
    if (WSAStartup(MAKEWORD(2, 2), &data)) stop("WSAStartup failed");
    print_version("ws2_32.dll");
    for (const int family : {AF_INET, AF_INET6})
        if (!plain_connection(family)) {
            printf("CONTROL FAILED: a plain %s connection carries no data\n", family_name(family));
            return CONTROL_FAILED;
        }
    for (const int family : {AF_INET, AF_INET6})
        for (const bool blocking : {true, false}) unconnected(family, blocking);
    retry(AF_INET);
    retry(AF_INET6);
    listen_after(AF_INET);
    duplicated();
    connect_ex();
    event_select();
    in_progress();
    shared_port();
    unbound_listen();
    for (const bool refused : {true, false}) receive_after_retry(refused);
    for (const bool refused : {true, false})
        for (const bool overlapped : {false, true}) closing_peer(refused, overlapped);
    two_listeners();
    booleans();
    printf("\nlines that differ from what we assume: %u\ncontrols failed: 0\n", differences);
    return CONTROLS_HOLD;
}
