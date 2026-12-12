// A loopback TCP proxy that holds every byte for a fixed time in each
// direction, so the socket link tests see an Internet link's latency on one
// machine.
//
// The proxy listens on 127.0.0.1:<listen port>. For each client it accepts
// it opens a connection to 127.0.0.1:<target port>, the real link server,
// and forwards everything both ways, sending each chunk it read exactly
// <delay> milliseconds after it arrived. TCP keeps the order, so the link
// sees an Internet path of a fixed one-way latency: no jitter, no loss and
// no reordering. The delay is the same for every byte, so a run's timing
// depends only on the delay, not on chance.
//
// Header-only and standalone (sockets and a thread) because the runners
// that use it define their own system-callback stubs.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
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

class LatencyProxy {
  public:
    ~LatencyProxy() { Stop(); }

    // Listen on listen_port and start forwarding to target_port in the
    // background. False if the listening socket cannot be set up.
    bool Start(uint16_t listen_port, uint16_t target_port, unsigned delay_ms) {
#if defined(_WIN32)
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
            return false;
#endif
        target_port_ = target_port;
        delay_ = std::chrono::milliseconds(delay_ms);
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == kProxyNoSocket)
            return false;
#if !defined(_WIN32)
        int one = 1;
        setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, (const char*)&one,
            sizeof(one));
#endif
        sockaddr_in a = Loopback(listen_port);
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

  private:
    typedef std::chrono::steady_clock Clock;

    struct Chunk {
        Clock::time_point due;
        std::vector<char> bytes;
    };

    // One direction of a connection: bytes read from `from`, waiting to be
    // written to `to`.
    struct Direction {
        std::deque<Chunk> queue;
        bool eof = false; // `from` closed; close `to` once drained
    };

    // A client (a) and its connection to the server (b).
    struct Pipe {
        proxy_socket_t a = kProxyNoSocket;
        proxy_socket_t b = kProxyNoSocket;
        Direction a_to_b, b_to_a;
        bool done = false;
    };

    static sockaddr_in Loopback(uint16_t port) {
        sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        return a;
    }

    static void NoDelay(proxy_socket_t s) {
        int one = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    }

    void Accept() {
        proxy_socket_t client = accept(listener_, nullptr, nullptr);
        if (client == kProxyNoSocket)
            return;
        proxy_socket_t server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a = Loopback(target_port_);
        if (server == kProxyNoSocket
            || connect(server, (sockaddr*)&a, sizeof(a)) != 0) {
            if (server != kProxyNoSocket)
                proxy_close(server);
            proxy_close(client);
            return;
        }
        NoDelay(client);
        NoDelay(server);
        Pipe p;
        p.a = client;
        p.b = server;
        pipes_.push_back(std::move(p));
    }

    // Read what `from` has into d's queue, due one delay from now.
    void Read(proxy_socket_t from, Direction& d) {
        char buf[4096];
        const int n = (int)recv(from, buf, sizeof(buf), 0);
        if (n <= 0) {
            d.eof = true;
            return;
        }
        Chunk c;
        c.due = Clock::now() + delay_;
        c.bytes.assign(buf, buf + n);
        d.queue.push_back(std::move(c));
    }

    // Write d's due chunks to `to`; false once `to` is unusable.
    static bool Flush(proxy_socket_t to, Direction& d) {
        const Clock::time_point now = Clock::now();
        while (!d.queue.empty() && d.queue.front().due <= now) {
            const std::vector<char>& bytes = d.queue.front().bytes;
            size_t off = 0;
            while (off < bytes.size()) {
                const int n = (int)send(to, bytes.data() + off,
                    (int)(bytes.size() - off), 0);
                if (n <= 0)
                    return false;
                off += (size_t)n;
            }
            d.queue.pop_front();
        }
        return true;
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
            const auto wait = std::chrono::duration_cast<std::chrono::microseconds>(
                next - Clock::now());
            timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = (long)std::max<long long>(0, (long long)wait.count());
            const int r = select((int)top + 1, &rd, nullptr, nullptr, &tv);
            if (r > 0 && FD_ISSET(listener_, &rd))
                Accept();
            for (Pipe& p : pipes_) {
                if (p.done)
                    continue;
                if (r > 0 && FD_ISSET(p.a, &rd))
                    Read(p.a, p.a_to_b);
                if (r > 0 && FD_ISSET(p.b, &rd))
                    Read(p.b, p.b_to_a);
                const bool ok = Flush(p.b, p.a_to_b) && Flush(p.a, p.b_to_a);
                // A side that closed is passed on once what it sent before
                // closing has been delivered, like a real path would.
                const bool drained_a = p.a_to_b.eof && p.a_to_b.queue.empty();
                const bool drained_b = p.b_to_a.eof && p.b_to_a.queue.empty();
                if (!ok || drained_a || drained_b) {
                    proxy_close(p.a);
                    proxy_close(p.b);
                    p.a = p.b = kProxyNoSocket;
                    p.done = true;
                }
            }
        }
    }

    proxy_socket_t listener_ = kProxyNoSocket;
    uint16_t target_port_ = 0;
    std::chrono::milliseconds delay_{ 0 };
    std::atomic<bool> running_{ false };
    std::thread thread_;
    std::vector<Pipe> pipes_;
};
