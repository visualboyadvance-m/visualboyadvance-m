// A loopback TCP proxy that gives the socket link tests the conditions of an
// Internet path on one machine.
//
// The proxy listens on 127.0.0.1:<listen port>. For each client it accepts
// it opens a connection to 127.0.0.1:<target port>, the real link server,
// and forwards everything both ways under a NetProfile:
//
//   delay=MS         one-way latency, both directions (--latency-ms)
//   up=MS, down=MS   one-way latency client->server and server->client,
//                    for a path slower one way (a home connection's upload)
//   jitter=MS        each chunk is held up to MS more, at random; TCP keeps
//                    the order, so a late chunk holds up the ones behind it
//   stall=MS/EVERY   about every EVERY ms (at random) a direction stops for
//                    MS, then delivers what piled up in one burst: a lost
//                    segment's retransmission, which TCP's in-order delivery
//                    turns into a stall rather than a loss
//   rate=KBITS       a direction carries at most KBITS kbit/s; what does not
//                    fit waits in the queue (bufferbloat: latency grows with
//                    the traffic)
//   frag[=MS]        a chunk every MS (5) goes out in up to four pieces
//                    0.3 ms apart, so the receiver sees messages split across
//                    reads: hundreds a second without slowing the line; 0
//                    splits every chunk, which does
//   merge            whatever is due goes out in one write, so the receiver
//                    sees several messages in one read
//   cut=MS           MS after it opens, the connection is reset (RST) both
//                    ways: a peer whose connection broke
//   recut=MS         every second connection is reset MS after it opens
//                    instead: a path that breaks again while the link is
//                    getting a broken connection back
//   blackhole=MS     MS after it opens, nothing more is delivered either way,
//                    and the sockets stay open: a peer that vanished (a
//                    laptop shut, Wi-Fi gone), which neither side is told of
//   idle=MS          a router's idle timeout: after MS without traffic either
//                    way the path is forgotten, and the next byte is met with
//                    a reset
//   seed=N           the random choices' seed (default 1), so a run can be
//                    repeated
//
// Settings are separated by commas, e.g. "up=80,down=40,jitter=30,frag".
// TCP has no loss or reordering to show the link: those turn into the
// stalls and bursts above, which is what an application sees of them.
//
// Header-only and standalone (sockets and a thread) because the runners
// that use it define their own system-callback stubs.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET proxy_socket_t;
static const proxy_socket_t kProxyNoSocket = INVALID_SOCKET;
static inline void proxy_close(proxy_socket_t s) { closesocket(s); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int proxy_socket_t;
static const proxy_socket_t kProxyNoSocket = -1;
static inline void proxy_close(proxy_socket_t s) { close(s); }
#endif

// An IPv4 dotted quad, strictly (four decimal octets, nothing else), into
// addr. inet_pton() is not in Windows XP's Winsock, and inet_addr() cannot
// tell 255.255.255.255 from a bad string.
static inline bool ParseIPv4(const char* text, in_addr* addr) {
    unsigned o[4];
    char end;
    if (sscanf(text, "%3u.%3u.%3u.%3u%c", &o[0], &o[1], &o[2], &o[3], &end) != 4)
        return false;
    for (unsigned v : o)
        if (v > 255)
            return false;
    for (const char* c = text; *c; ++c)
        if (!((*c >= '0' && *c <= '9') || *c == '.'))
            return false;
    addr->s_addr = htonl((o[0] << 24) | (o[1] << 16) | (o[2] << 8) | o[3]);
    return true;
}

// Whether 127.0.0.1:port can be bound, for TCP (type SOCK_STREAM) or UDP.
static inline bool LoopbackPortFree(uint16_t port, int type) {
    proxy_socket_t s = socket(AF_INET, type, 0);
    if (s == kProxyNoSocket)
        return false;
#if defined(_WIN32)
    // Without it Windows lets a second socket share a port in use.
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof(one));
#endif
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(port);
    const bool free = bind(s, (sockaddr*)&a, sizeof(a)) == 0;
    proxy_close(s);
    return free;
}

// The link's port for a test run by process pid: one in 20000-29999, below
// every system's ephemeral ports and clear of the well-known services, that
// is free for TCP and UDP, with the port 10000 below it free for the latency
// proxy. The pid keeps tests that run at once apart, but alone it is not
// enough: pids 10000 apart give the same port, and another program (or, on
// Windows, a reserved range) can have it.
static inline uint16_t FreeLinkTestPort(int pid) {
#if defined(_WIN32)
    WSADATA wsa;
    const bool started = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
#endif
    const unsigned first = (unsigned)pid % 10000;
    unsigned port = 20000 + first;
    for (unsigned i = 0; i < 200; ++i) {
        // Far from the ports the next pids start with.
        const unsigned p = 20000 + (first + i * 3331) % 10000;
        if (LoopbackPortFree((uint16_t)p, SOCK_STREAM)
            && LoopbackPortFree((uint16_t)p, SOCK_DGRAM)
            && LoopbackPortFree((uint16_t)(p - 10000), SOCK_STREAM)) {
            port = p;
            break;
        }
    }
#if defined(_WIN32)
    if (started)
        WSACleanup();
#endif
    return (uint16_t)port;
}

// The conditions of the path; all zero is a plain loopback relay.
struct NetProfile {
    unsigned up_ms = 0;        // client -> server
    unsigned down_ms = 0;      // server -> client
    unsigned jitter_ms = 0;
    unsigned stall_ms = 0;
    unsigned stall_every_ms = 0;
    unsigned rate_kbits = 0;
    bool fragment = false;
    unsigned frag_every_ms = 5;
    bool merge = false;
    unsigned cut_ms = 0;
    unsigned recut_ms = 0;
    unsigned blackhole_ms = 0;
    unsigned idle_ms = 0;
    uint32_t seed = 1;
    bool given = false; // a --net or --latency-ms asked for the proxy

    bool active() const { return given; }

    // Whether the path breaks the connection: the session cannot finish.
    bool breaks() const { return cut_ms || blackhole_ms || idle_ms; }

    void SetDelay(unsigned ms) {
        up_ms = down_ms = ms;
        given = true;
    }

    // Adds the settings in `spec` (see the top of this file). False, with
    // the offending setting in *bad, when one is not understood.
    bool Parse(const char* spec, std::string* bad = nullptr) {
        given = true;
        std::string s(spec ? spec : "");
        size_t pos = 0;
        while (pos <= s.size()) {
            size_t end = s.find(',', pos);
            if (end == std::string::npos)
                end = s.size();
            const std::string item = s.substr(pos, end - pos);
            pos = end + 1;
            if (item.empty())
                continue;
            const size_t eq = item.find('=');
            const std::string key = item.substr(0, eq);
            const std::string val = eq == std::string::npos ? "" : item.substr(eq + 1);
            const unsigned n = (unsigned)strtoul(val.c_str(), nullptr, 10);
            if (key == "delay")
                up_ms = down_ms = n;
            else if (key == "up")
                up_ms = n;
            else if (key == "down")
                down_ms = n;
            else if (key == "jitter")
                jitter_ms = n;
            else if (key == "stall") {
                const size_t slash = val.find('/');
                stall_ms = n;
                stall_every_ms = slash == std::string::npos
                    ? 5000
                    : (unsigned)strtoul(val.c_str() + slash + 1, nullptr, 10);
            } else if (key == "rate")
                rate_kbits = n;
            else if (key == "frag") {
                fragment = true;
                frag_every_ms = val.empty() ? 5 : n;
            }
            else if (key == "merge")
                merge = true;
            else if (key == "cut")
                cut_ms = n;
            else if (key == "recut")
                recut_ms = n;
            else if (key == "blackhole")
                blackhole_ms = n;
            else if (key == "idle")
                idle_ms = n;
            else if (key == "seed")
                seed = n;
            else {
                if (bad)
                    *bad = item;
                return false;
            }
        }
        return true;
    }

    // The settings as Parse() takes them, to hand a profile to the child.
    std::string Spec() const {
        char buf[256];
        snprintf(buf, sizeof(buf),
            "up=%u,down=%u,jitter=%u,stall=%u/%u,rate=%u,cut=%u,recut=%u,blackhole=%u,"
            "idle=%u,seed=%u%s",
            up_ms, down_ms, jitter_ms, stall_ms, stall_every_ms, rate_kbits,
            cut_ms, recut_ms, blackhole_ms, idle_ms, (unsigned)seed,
            merge ? ",merge" : "");
        std::string spec = buf;
        if (fragment)
            spec += ",frag=" + std::to_string(frag_every_ms);
        return spec;
    }

    std::string Describe() const {
        char frag[48] = "";
        if (fragment)
            snprintf(frag, sizeof(frag), ", frag every %u ms", frag_every_ms);
        char buf[360];
        snprintf(buf, sizeof(buf),
            "up %u ms, down %u ms, jitter %u ms, stall %u ms/%u ms, "
            "rate %u kbit/s%s%s, cut %u ms, recut %u ms, blackhole %u ms, idle %u ms, "
            "seed %u",
            up_ms, down_ms, jitter_ms, stall_ms, stall_every_ms, rate_kbits,
            frag, merge ? ", merge" : "", cut_ms, recut_ms, blackhole_ms, idle_ms,
            (unsigned)seed);
        return buf;
    }
};

class LatencyProxy {
  public:
    ~LatencyProxy() { Stop(); }

    // Listen on listen_port and start forwarding to target_port in the
    // background, `delay_ms` each way. False if the listening socket cannot
    // be set up.
    bool Start(uint16_t listen_port, uint16_t target_port, unsigned delay_ms) {
        NetProfile p;
        p.SetDelay(delay_ms);
        return Start(listen_port, target_port, p);
    }

    bool Start(uint16_t listen_port, uint16_t target_port, const NetProfile& net) {
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            return false;
#endif
        target_port_ = target_port;
        net_ = net;
        rng_.seed(net.seed);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == kProxyNoSocket)
            return false;
#if !defined(_WIN32)
        int one = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, (const char*)&one,
            sizeof(one));
#endif
        sockaddr_in a = Address(listen_port);
        if (bind(listener_, (sockaddr*)&a, sizeof(a)) != 0
            || listen(listener_, 8) != 0) {
            proxy_close(listener_);
            listener_ = kProxyNoSocket;
            return false;
        }
        running_ = true;
        thread_ = std::thread([this] { Run(); });
        return true;
    }

    void Stop() {
        if (!running_.exchange(false))
            return;
        thread_.join();
        for (Pipe& p : pipes_) {
            if (p.a != kProxyNoSocket)
                proxy_close(p.a);
            if (p.b != kProxyNoSocket)
                proxy_close(p.b);
        }
        pipes_.clear();
        proxy_close(listener_);
        listener_ = kProxyNoSocket;
#if defined(_WIN32)
        WSACleanup();
#endif
    }

    // The address the proxy listens on and finds the server at: loopback
    // unless set (before Start()), as a test across two hosts does
    // (link_remote.h). A dotted IPv4 address.
    void SetAddress(const std::string& addr) { address_ = addr; }

    // How many connections the path has broken (cut, idle timeout).
    int Broken() const { return broken_; }

    // Bytes carried client -> server and server -> client, so far.
    uint64_t BytesUp() const { return bytes_up_; }
    uint64_t BytesDown() const { return bytes_down_; }

  private:
    typedef std::chrono::steady_clock Clock;
    typedef std::chrono::microseconds Us;

    struct Chunk {
        Clock::time_point due;
        std::vector<char> bytes;
        bool split_rest = false; // a later piece of a split chunk
    };

    // One direction of a connection: bytes read from `from`, waiting to be
    // written to `to`.
    struct Direction {
        std::deque<Chunk> queue;
        bool eof = false;            // `from` closed; close `to` once drained
        bool refused = false;        // `to` closed: what is for it is dropped
        Clock::time_point last_due;  // nothing is delivered before this
        Clock::time_point line_free; // when the rate limit frees the line
        Clock::time_point next_stall;
        Clock::time_point next_split;
        unsigned delay_ms = 0;
    };

    // A client (a) and its connection to the server (b).
    struct Pipe {
        proxy_socket_t a = kProxyNoSocket;
        proxy_socket_t b = kProxyNoSocket;
        Direction a_to_b, b_to_a;
        Clock::time_point opened;
        Clock::time_point last_traffic;
        unsigned cut_ms = 0; // when it is reset: the profile's cut or recut
        bool done = false;
    };

    sockaddr_in Address(uint16_t port) const {
        sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (!address_.empty())
            ParseIPv4(address_.c_str(), &a.sin_addr);
        return a;
    }

    // No Nagle delay, as the link itself sets; and a write to a side that
    // has gone must fail, not raise SIGPIPE, which kills the process
    // hosting the proxy: a game runner whose session ended and whose other
    // side closed first (send() below passes MSG_NOSIGNAL where there is no
    // SO_NOSIGPIPE).
    static void SetUp(proxy_socket_t s) {
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
#if defined(SO_NOSIGPIPE)
        setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char*)&one, sizeof(one));
#endif
    }

    // Close with a reset, as a broken path's endpoint sees it.
    static void Reset(proxy_socket_t s) {
        linger l;
        l.l_onoff = 1;
        l.l_linger = 0;
        setsockopt(s, SOL_SOCKET, SO_LINGER, (const char*)&l, sizeof(l));
        proxy_close(s);
    }

    unsigned Random(unsigned max) {
        if (max == 0)
            return 0;
        return (unsigned)(rng_() % (max + 1));
    }

    Clock::time_point NextStall(Clock::time_point from) {
        // Exponential gaps, so stalls come at random but EVERY ms apart on
        // average.
        std::exponential_distribution<double> gap(1.0 / net_.stall_every_ms);
        return from + Us((long long)(gap(rng_) * 1000.0));
    }

    void Accept() {
        proxy_socket_t client = accept(listener_, nullptr, nullptr);
        if (client == kProxyNoSocket)
            return;
        proxy_socket_t server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a = Address(target_port_);
        if (server == kProxyNoSocket
            || connect(server, (sockaddr*)&a, sizeof(a)) != 0) {
            if (server != kProxyNoSocket)
                proxy_close(server);
            proxy_close(client);
            return;
        }
        SetUp(client);
        SetUp(server);
        Pipe p;
        p.a = client;
        p.b = server;
        p.opened = p.last_traffic = Clock::now();
        p.cut_ms = net_.recut_ms && connections_++ % 2 ? net_.recut_ms : net_.cut_ms;
        p.a_to_b.delay_ms = net_.up_ms;
        p.b_to_a.delay_ms = net_.down_ms;
        for (Direction* d : { &p.a_to_b, &p.b_to_a }) {
            d->last_due = d->line_free = p.opened;
            if (net_.stall_ms && net_.stall_every_ms)
                d->next_stall = NextStall(p.opened);
        }
        pipes_.push_back(std::move(p));
    }

    // When bytes read now are delivered, under the path's conditions.
    Clock::time_point Due(Direction& d, size_t bytes, Clock::time_point now) {
        Clock::time_point due = now + std::chrono::milliseconds(d.delay_ms)
            + std::chrono::milliseconds(Random(net_.jitter_ms));
        if (net_.stall_ms && net_.stall_every_ms && now >= d.next_stall) {
            // This chunk's segment was lost: it, and so everything after
            // it, waits for the retransmission.
            due += std::chrono::milliseconds(net_.stall_ms);
            d.next_stall = NextStall(now);
        }
        if (net_.rate_kbits) {
            // kbit/s is bits per ms: the line is busy this long with them.
            const Clock::time_point start = std::max(now, d.line_free);
            d.line_free = start + Us((long long)bytes * 8 * 1000 / net_.rate_kbits);
            due = std::max(due, d.line_free + std::chrono::milliseconds(d.delay_ms));
        }
        due = std::max(due, d.last_due); // TCP delivers in order
        d.last_due = due;
        return due;
    }

    // Read what `from` has into d's queue; false when the path is broken.
    bool Read(Pipe& p, proxy_socket_t from, Direction& d) {
        char buf[4096];
        const int n = (int)recv(from, buf, sizeof(buf), 0);
        if (n <= 0) {
            d.eof = true;
            return true;
        }
        if (d.refused)
            return true; // for a side that has closed
        const Clock::time_point now = Clock::now();
        if (net_.idle_ms
            && now - p.last_traffic > std::chrono::milliseconds(net_.idle_ms))
            return false; // the router forgot the path: this byte meets a reset
        p.last_traffic = now;
        (&d == &p.a_to_b ? bytes_up_ : bytes_down_) += (uint64_t)n;
        if (Blackholed(p, now))
            return true; // dropped on the floor; the sender is not told
        if (!net_.fragment || n < 2 || now < d.next_split) {
            Chunk c;
            c.due = Due(d, (size_t)n, now);
            c.bytes.assign(buf, buf + n);
            d.queue.push_back(std::move(c));
            return true;
        }
        // Up to four pieces, cut at random. Flush() writes each on a later
        // pass than the one before, 0.3 ms apart: the reader wakes for the
        // first. Splitting every chunk holds every later one back behind
        // the pieces, which at thousands a second slows the line.
        d.next_split = now + std::chrono::milliseconds(net_.frag_every_ms);
        const Clock::time_point due = Due(d, (size_t)n, now);
        int cuts[3];
        int ncuts = (int)Random(3);
        ncuts = std::min(ncuts, n - 1);
        for (int i = 0; i < ncuts; i++)
            cuts[i] = 1 + (int)Random((unsigned)(n - 2));
        std::sort(cuts, cuts + ncuts);
        int start = 0;
        for (int i = 0; i <= ncuts; i++) {
            const int end = i < ncuts ? cuts[i] : n;
            if (end <= start)
                continue;
            Chunk c;
            c.due = due + Us(300 * i);
            d.last_due = std::max(d.last_due, c.due);
            c.split_rest = i > 0;
            c.bytes.assign(buf + start, buf + end);
            d.queue.push_back(std::move(c));
            start = end;
        }
        return true;
    }

    bool Blackholed(const Pipe& p, Clock::time_point now) const {
        return net_.blackhole_ms
            && now - p.opened >= std::chrono::milliseconds(net_.blackhole_ms);
    }

    // Write d's due chunks to `to`; false once `to` is unusable.
    bool Flush(proxy_socket_t to, Direction& d) {
        const Clock::time_point now = Clock::now();
        std::vector<char> merged;
        bool sent = false;
        while (!d.queue.empty() && d.queue.front().due <= now) {
            if (sent && d.queue.front().split_rest)
                break; // the rest of a split chunk goes on the next pass
            sent = true;
            if (net_.merge) {
                const std::vector<char>& b = d.queue.front().bytes;
                merged.insert(merged.end(), b.begin(), b.end());
                d.queue.pop_front();
                continue;
            }
            if (!SendAll(to, d.queue.front().bytes))
                return false;
            d.queue.pop_front();
        }
        return merged.empty() || SendAll(to, merged);
    }

    static bool SendAll(proxy_socket_t to, const std::vector<char>& bytes) {
        size_t off = 0;
        while (off < bytes.size()) {
#if defined(MSG_NOSIGNAL)
            const int flags = MSG_NOSIGNAL;
#else
            const int flags = 0;
#endif
            const int n = (int)send(to, bytes.data() + off,
                (int)(bytes.size() - off), flags);
            if (n <= 0)
                return false;
            off += (size_t)n;
        }
        return true;
    }

    void Break(Pipe& p) {
        Reset(p.a);
        Reset(p.b);
        p.a = p.b = kProxyNoSocket;
        p.done = true;
        broken_++;
    }

    void Run() {
        while (running_) {
            fd_set rd;
            FD_ZERO(&rd);
            proxy_socket_t top = listener_;
            FD_SET(listener_, &rd);
            Clock::time_point next = Clock::now() + std::chrono::milliseconds(5);
            for (Pipe& p : pipes_) {
                if (p.done)
                    continue;
                if (!p.a_to_b.eof) {
                    FD_SET(p.a, &rd);
                    top = std::max(top, p.a);
                }
                if (!p.b_to_a.eof) {
                    FD_SET(p.b, &rd);
                    top = std::max(top, p.b);
                }
                if (!p.a_to_b.queue.empty())
                    next = std::min(next, p.a_to_b.queue.front().due);
                if (!p.b_to_a.queue.empty())
                    next = std::min(next, p.b_to_a.queue.front().due);
            }
            const auto wait = std::chrono::duration_cast<Us>(next - Clock::now());
            timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = (long)std::max<long long>(0, (long long)wait.count());
            const int r = select((int)top + 1, &rd, nullptr, nullptr, &tv);
            if (r > 0 && FD_ISSET(listener_, &rd))
                Accept();
            const Clock::time_point now = Clock::now();
            for (Pipe& p : pipes_) {
                if (p.done)
                    continue;
                if (p.cut_ms && now - p.opened >= std::chrono::milliseconds(p.cut_ms)) {
                    Break(p);
                    continue;
                }
                bool ok = true;
                if (r > 0 && FD_ISSET(p.a, &rd))
                    ok = Read(p, p.a, p.a_to_b);
                if (ok && r > 0 && FD_ISSET(p.b, &rd))
                    ok = Read(p, p.b, p.b_to_a);
                if (!ok) {
                    Break(p);
                    continue;
                }
                if (Blackholed(p, now)) {
                    p.a_to_b.queue.clear();
                    p.b_to_a.queue.clear();
                }
                // A write that fails is to a side that has closed. What was
                // on its way there is lost and nothing more: what that side
                // sent before it closed (its goodbye) is still on its way
                // the other way, ahead of the reset a real path would answer
                // with, and the read of that side ends the connection once
                // it is delivered.
                if (!p.a_to_b.refused && !Flush(p.b, p.a_to_b)) {
                    p.a_to_b.refused = true;
                    p.a_to_b.queue.clear();
                }
                if (!p.b_to_a.refused && !Flush(p.a, p.b_to_a)) {
                    p.b_to_a.refused = true;
                    p.b_to_a.queue.clear();
                }
                ok = !(p.a_to_b.refused && p.b_to_a.refused);
                // A side that closed is passed on once what it sent before
                // closing has been delivered, like a real path would; a
                // vanished path passes nothing on.
                const bool drained_a = p.a_to_b.eof && p.a_to_b.queue.empty();
                const bool drained_b = p.b_to_a.eof && p.b_to_a.queue.empty();
                if (!ok || ((drained_a || drained_b) && !Blackholed(p, now))) {
                    proxy_close(p.a);
                    proxy_close(p.b);
                    p.a = p.b = kProxyNoSocket;
                    p.done = true;
                }
            }
        }
    }

    proxy_socket_t listener_ = kProxyNoSocket;
    std::string address_;
    uint16_t target_port_ = 0;
    NetProfile net_;
    std::mt19937 rng_;
    std::atomic<bool> running_{ false };
    std::atomic<int> broken_{ 0 };
    unsigned connections_ = 0;
    std::atomic<uint64_t> bytes_up_{ 0 }, bytes_down_{ 0 };
    std::thread thread_;
    std::vector<Pipe> pipes_;
};
