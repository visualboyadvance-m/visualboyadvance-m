// Running a link test's two players on two hosts.
//
// Every link test runner starts its second player itself (a fork() on POSIX,
// the executable run again on Windows) and meets it at a barrier over a pipe.
// Given, with otherwise the same arguments on both hosts,
//
//   --remote-listen ADDR[:PORT]    on one host, and
//   --remote-connect HOST[:PORT]   on the other,
//
// the runner on the listening host is player 0, the link server (and the
// latency proxy, with --net or --latency-ms), and the runner on the
// connecting host is player 1, in place of the second process; the barrier
// is a TCP connection between them. ADDR is the listening host's IPv4
// address, which the barrier, the link server and the proxy bind (never all
// interfaces), and HOST that address (or a name for it) as the connecting
// host reaches it. The barrier takes PORT (default 25738), the link PORT + 1
// and the proxy PORT + 2, so a firewall in front of the listening host must
// let those three in; nothing is needed on the connecting host, which can be
// behind NAT. Either host can start first: the listener waits for the
// connection and the other host keeps trying, for up to kRemoteWaitSeconds.
//
// Each side says which runner and test it is running when it connects, and
// a mismatch fails both. The socket and wireless runners name each second
// player a test starts as it starts it, so the connecting host runs those
// in turn; the game runners' second player is the whole session as player 1.
//
// Only the socket links, and the game runners' button press mode (whose
// server runs both games on the listening host), can cross hosts: the IPC
// ones are one host's shared memory.
//
// Example (Pokémon Emerald's battle over the wireless adapter, between a
// Mac at 192.168.1.20 and a PC):
//
//   mac$ emerald_link_runner --mode socket --link rfu ... --remote-listen 192.168.1.20
//   pc$  emerald_link_runner --mode socket --link rfu ... --remote-connect 192.168.1.20

#pragma once

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "core/gba/linkUpnp.h"
#include "link_latency_proxy.h" // the socket headers and proxy_socket_t

#if !defined(_WIN32)
#include <netdb.h>
#include <poll.h>
#endif

static const unsigned kRemoteWaitSeconds = 600;
static const uint16_t kRemoteDefaultPort = 25738;

class RemotePeer {
  public:
    static RemotePeer& Get() {
        static RemotePeer peer;
        return peer;
    }

    bool active() const { return mode_ != kNone; }
    bool listening() const { return mode_ == kListen; }
    // Player 0 on the listening host, player 1 on the connecting one.
    int player() const { return mode_ == kConnect ? 1 : 0; }

    // Take --remote-listen or --remote-connect at argv[*i] (and its value);
    // false for any other argument.
    bool ParseArg(int argc, char** argv, int* i) {
        const bool listen = strcmp(argv[*i], "--remote-listen") == 0;
        if (!listen && strcmp(argv[*i], "--remote-connect") != 0)
            return false;
        if (*i + 1 >= argc)
            Die("%s needs an address", argv[*i]);
        std::string v = argv[++*i];
        const size_t colon = v.rfind(':');
        port_ = kRemoteDefaultPort;
        if (colon != std::string::npos) {
            port_ = (uint16_t)atoi(v.c_str() + colon + 1);
            v.resize(colon);
        }
        if (v.empty() || port_ == 0 || port_ > 65533)
            Die("bad %s value %s", argv[*i - 1], argv[*i]);
        // The listener binds it, so it must be an address, not a name.
        in_addr check;
        if (listen && !ParseIPv4(v.c_str(), &check))
            Die("--remote-listen needs this host's IPv4 address, not %s",
                v.c_str());
        host_ = v;
        mode_ = listen ? kListen : kConnect;
        return true;
    }

    // The link's port, the proxy's, and the address the link server and the
    // proxy bind (the listener's) or the client connects to.
    uint16_t link_port() const { return (uint16_t)(port_ + 1); }
    uint16_t proxy_port() const { return (uint16_t)(port_ + 2); }
    const std::string& host() const { return host_; }

    // Listen for, or connect to, the other host, and check that both run
    // `what` (the runner and its test). Dies on failure.
    void Open(const std::string& what) {
        if (sock_ != kProxyNoSocket)
            return;
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            Die("WSAStartup failed");
#endif
        sockaddr_in a = Resolve(host_, port_);
        const auto give_up = std::chrono::steady_clock::now()
            + std::chrono::seconds(kRemoteWaitSeconds);
        if (mode_ == kListen) {
            proxy_socket_t l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (l == kProxyNoSocket)
                Die("socket failed");
            int one = 1;
            setsockopt(l, SOL_SOCKET, SO_REUSEADDR, (const char*)&one,
                sizeof(one));
            if (bind(l, (sockaddr*)&a, sizeof(a)) != 0 || listen(l, 1) != 0)
                Die("cannot listen on %s:%u", host_.c_str(), (unsigned)port_);
            fprintf(stderr, "remote: waiting on %s:%u for the other host\n",
                host_.c_str(), (unsigned)port_);
            for (;;) {
                if (Readable(l, 1000)) {
                    sock_ = accept(l, nullptr, nullptr);
                    if (sock_ != kProxyNoSocket)
                        break;
                }
                if (std::chrono::steady_clock::now() > give_up)
                    Die("the other host never connected");
            }
            proxy_close(l);
        } else {
            fprintf(stderr, "remote: connecting to %s:%u\n", host_.c_str(),
                (unsigned)port_);
            for (;;) {
                proxy_socket_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (s == kProxyNoSocket)
                    Die("socket failed");
                if (connect(s, (sockaddr*)&a, sizeof(a)) == 0) {
                    sock_ = s;
                    break;
                }
                proxy_close(s);
                if (std::chrono::steady_clock::now() > give_up)
                    Die("cannot reach %s:%u", host_.c_str(), (unsigned)port_);
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        }
        int one = 1;
        setsockopt(sock_, IPPROTO_TCP, TCP_NODELAY, (const char*)&one,
            sizeof(one));
#if defined(SO_NOSIGPIPE)
        setsockopt(sock_, SOL_SOCKET, SO_NOSIGPIPE, (const char*)&one,
            sizeof(one));
#endif
        // Both say what they run; both check.
        SendString(what);
        const std::string theirs = ReceiveString();
        if (theirs != what)
            Die("the other host runs \"%s\", this one \"%s\"", theirs.c_str(),
                what.c_str());
        fprintf(stderr, "remote: connected (%s)\n", what.c_str());
    }

    // ---- The barrier's transport ----

    bool WriteAll(const void* p, size_t n) {
        const char* c = (const char*)p;
        while (n > 0) {
            const int w = (int)send(sock_, c, (int)n, kSendFlags);
            if (w <= 0)
                return false;
            c += w;
            n -= (size_t)w;
        }
        return true;
    }

    // Bytes read, 0 when none are waiting, -1 once the other host is gone.
    int ReadAvailable(void* buf, size_t cap) {
        if (closed_)
            return -1;
        if (!Readable(sock_, 0))
            return 0;
        const int n = (int)recv(sock_, (char*)buf, (int)cap, 0);
        if (n <= 0) {
            closed_ = true;
            return -1;
        }
        return n;
    }

    // Up to `ms` for the other host's next bytes.
    void WaitReadable(int ms) { (void)Readable(sock_, ms); }

    // One byte, waiting for it; -1 if the other host is gone.
    int ReadByte() {
        uint8_t c;
        for (;;) {
            const int n = ReadAvailable(&c, 1);
            if (n < 0)
                return -1;
            if (n == 1)
                return c;
            WaitReadable(100);
        }
    }

    void SendString(const std::string& s) {
        const uint8_t len[2] = { (uint8_t)s.size(), (uint8_t)(s.size() >> 8) };
        if (!WriteAll(len, 2) || !WriteAll(s.data(), s.size()))
            Die("the other host is gone");
    }

    // A string the other host sent; `eof_ok` returns "" if it has closed
    // the connection instead.
    std::string ReceiveString(bool eof_ok = false) {
        const int lo = ReadByte();
        const int hi = lo < 0 ? -1 : ReadByte();
        if (hi < 0) {
            if (eof_ok)
                return std::string();
            Die("the other host is gone");
        }
        std::string s((size_t)(lo | (hi << 8)), '\0');
        for (char& c : s) {
            const int b = ReadByte();
            if (b < 0)
                Die("the other host is gone");
            c = (char)b;
        }
        return s;
    }

    void Close() {
        if (sock_ != kProxyNoSocket) {
            proxy_close(sock_);
            sock_ = kProxyNoSocket;
        }
    }

    [[noreturn]] static void Die(const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        fprintf(stderr, "FAIL [remote]: ");
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
        va_end(ap);
        _exit(1);
    }

  private:
    enum Mode { kNone, kListen, kConnect };

#if defined(MSG_NOSIGNAL)
    static const int kSendFlags = MSG_NOSIGNAL;
#else
    static const int kSendFlags = 0;
#endif

    static sockaddr_in Resolve(const std::string& host, uint16_t port) {
        sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        if (ParseIPv4(host.c_str(), &a.sin_addr))
            return a;
        addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
            Die("cannot resolve %s", host.c_str());
        a.sin_addr = ((sockaddr_in*)res->ai_addr)->sin_addr;
        freeaddrinfo(res);
        return a;
    }

    static bool Readable(proxy_socket_t s, int ms) {
        fd_set r;
        FD_ZERO(&r);
        FD_SET(s, &r);
        timeval tv;
        tv.tv_sec = ms / 1000;
        tv.tv_usec = (ms % 1000) * 1000;
        return select((int)s + 1, &r, nullptr, nullptr, &tv) > 0;
    }

    Mode mode_ = kNone;
    std::string host_;
    uint16_t port_ = kRemoteDefaultPort;
    proxy_socket_t sock_ = kProxyNoSocket;
    bool closed_ = false;
};

// ---- For the runners ----
//
// These use the core's link globals, so include this after gbaLink.h.

// The link test port and the address the server binds, for a runner's main()
// once its arguments are parsed: the remote ones if the test crosses hosts.
static inline void RemoteSetUpLinkAddress() {
    RemotePeer& r = RemotePeer::Get();
    if (!r.active())
        return;
    // A test asks no router for anything: the listener binds a real
    // address, which the core would otherwise forward with UPnP.
    link_upnp::SetEnabled(false);
    IP_LINK_PORT = r.link_port();
    if (r.listening())
        IP_LINK_BIND_ADDRESS = r.host();
}

// Where the client connects: the server's host (the listening host's
// address when the test crosses hosts).
static inline const char* RemoteServerHost() {
    RemotePeer& r = RemotePeer::Get();
    return r.active() ? r.host().c_str() : "127.0.0.1";
}

// The latency proxy's port: `local` (each runner's own choice) unless the
// test crosses hosts.
static inline uint16_t RemoteProxyPort(uint16_t local) {
    RemotePeer& r = RemotePeer::Get();
    return r.active() ? r.proxy_port() : local;
}

// Start the latency proxy where both hosts can reach it.
static inline bool RemoteStartProxy(LatencyProxy& proxy, uint16_t listen_port,
    uint16_t target_port, const NetProfile& net) {
    RemotePeer& r = RemotePeer::Get();
    if (r.active())
        proxy.SetAddress(r.host());
    return proxy.Start(listen_port, target_port, net);
}
