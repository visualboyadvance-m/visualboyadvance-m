// Before the stream's header: SFML's headers bring in windows.h, which must
// come after winsock2.h (MinGW warns, and the build treats it as an error).
#if defined(_WIN32)
#include <winsock2.h>
#include <mstcpip.h>
#else
#include <sys/socket.h>
#if __has_include(<netinet/tcp.h>) && !defined(macintosh)
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif
#endif

#include "core/gba/internal/gbaLinkStream.h"

#include <cstring>

namespace {

// How much is read from the socket at a time.
constexpr size_t kReadChunk = 4096;
// The longest SFML packet taken: anything longer is not one of ours (a
// stream out of step), and waiting for it would wait forever.
constexpr uint32_t kMaxPacketBytes = 1024 * 1024;

// TCP keepalive on the session's connections: the system probes one that
// has been quiet kKeepIdleSeconds, every kKeepIntervalSeconds, and gives it
// up after kKeepProbes go unanswered. A connection can die without a word
// reaching this end -- the reset that closed it lost on the way, a NAT
// that forgot it, a path that changed -- and a side with nothing to send
// (a slave waiting for its master's next transfer) then waited on it for
// good while the other waited for it to come back. The link cannot time
// out silence itself: a master that stops emulating (a dialog, a minimized
// window) sends nothing, and its slaves must wait for it. The system
// answers the probes all the same, and a peer that is gone answers them
// with a reset, so the stream finds the drop and resumes.
constexpr int kKeepIdleSeconds = 4;
constexpr int kKeepIntervalSeconds = 1;
constexpr int kKeepProbes = 4;

void KeepAlive(sf::TcpSocket& sock)
{
    const sf::SocketHandle fd = sock.getNativeHandle();
#if defined(_WIN32)
    if (fd == INVALID_SOCKET)
        return;
    // Windows sends 10 probes (Vista on), at this interval.
    tcp_keepalive ka = {};
    ka.onoff = 1;
    ka.keepalivetime = kKeepIdleSeconds * 1000;
    ka.keepaliveinterval = kKeepIntervalSeconds * 1000;
    DWORD returned = 0;
    WSAIoctl(fd, SIO_KEEPALIVE_VALS, &ka, sizeof(ka), nullptr, 0, &returned, nullptr, nullptr);
#elif defined(SO_KEEPALIVE)
    if (fd < 0)
        return;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char*)&on, sizeof(on));
#if defined(TCP_KEEPIDLE)
    int idle = kKeepIdleSeconds;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, (const char*)&idle, sizeof(idle));
#elif defined(TCP_KEEPALIVE) // macOS
    int idle = kKeepIdleSeconds;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPALIVE, (const char*)&idle, sizeof(idle));
#endif
#if defined(TCP_KEEPINTVL)
    int interval = kKeepIntervalSeconds;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, (const char*)&interval, sizeof(interval));
#endif
#if defined(TCP_KEEPCNT)
    int probes = kKeepProbes;
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, (const char*)&probes, sizeof(probes));
#endif
#else
    (void)fd;
#endif
    (void)kKeepProbes;
}

}  // namespace

void LinkStream::Begin(bool resumable)
{
    active_ = true;
    resumable_ = resumable;
    suspended_ = false;
    dropped_ = false;
    log_.clear();
    log_.shrink_to_fit();
    log_end_ = 0;
    log_size_ = 0;
    tx_written_ = 0;
    rx_.clear();
    rx_off_ = 0;
    rx_total_ = 0;
    sock_.setBlocking(false);
    KeepAlive(sock_);
}

void LinkStream::Close(int linger_ms)
{
    if (linger_ms > 0 && active_ && !suspended_ && !dropped_) {
        sf::Clock clock;
        Flush();
        while (!suspended_ && !dropped_ && tx_written_ < log_end_
               && clock.getElapsedTime().asMilliseconds() < linger_ms) {
            sf::sleep(sf::milliseconds(1));
            Flush();
        }
        if (!suspended_ && !dropped_) {
#if defined(_WIN32)
            (void)::shutdown((SOCKET)sock_.getNativeHandle(), SD_SEND);
#else
            (void)::shutdown((int)sock_.getNativeHandle(), SHUT_WR);
#endif
            uint8_t chunk[kReadChunk];
            for (;;) {
                size_t got = 0;
                const sf::Socket::Status st = sock_.receive(chunk, sizeof(chunk), got);
                if (st == sf::Socket::Status::Done)
                    continue;
                if (st != sf::Socket::Status::NotReady && st != sf::Socket::Status::Partial)
                    break; // the peer closed too
                const int left = linger_ms - (int)clock.getElapsedTime().asMilliseconds();
                if (left <= 0)
                    break;
                sf::SocketSelector sel;
                sel.add(sock_);
                (void)sel.wait(sf::milliseconds(left));
            }
        }
    }
    sock_.disconnect();
    active_ = false;
    resumable_ = false;
    suspended_ = false;
    dropped_ = false;
    log_.clear();
    log_.shrink_to_fit();
    log_end_ = 0;
    log_size_ = 0;
    tx_written_ = 0;
    rx_.clear();
    rx_off_ = 0;
    rx_total_ = 0;
}

void LinkStream::Lost()
{
    sock_.disconnect();
    if (resumable_)
        suspended_ = true;
    else
        dropped_ = true;
}

void LinkStream::LogAppend(const uint8_t* data, size_t size)
{
    // Grow the ring (a power of two) as far as the maximum; past it the
    // oldest bytes go.
    if (log_size_ + size > log_.size() && log_.size() < kMaxReplayBytes) {
        const size_t old_cap = log_.size();
        size_t cap = old_cap ? old_cap : 4096;
        while (cap < log_size_ + size && cap < kMaxReplayBytes)
            cap *= 2;
        // Lay the bytes kept out at their positions in the bigger ring.
        std::vector<uint8_t> ring(cap);
        const uint64_t start = LogStart();
        for (size_t i = 0; i < log_size_; i++)
            ring[(size_t)((start + i) & (cap - 1))] = log_[(size_t)((start + i) & (old_cap - 1))];
        log_.swap(ring);
    }
    const size_t cap = log_.size();
    if (size >= cap) {
        // Only the last cap bytes can be kept.
        data += size - cap;
        log_end_ += size - cap;
        log_size_ = 0;
        size = cap;
    }
    for (size_t i = 0; i < size; i++)
        log_[(size_t)((log_end_ + i) & (cap - 1))] = data[i];
    log_end_ += size;
    log_size_ += size;
    if (log_size_ > cap)
        log_size_ = cap;
}

size_t LinkStream::LogCopy(uint64_t from, uint8_t* out, size_t size) const
{
    const size_t cap = log_.size();
    if (cap == 0)
        return 0;
    for (size_t i = 0; i < size; i++)
        out[i] = log_[(size_t)((from + i) & (cap - 1))];
    return size;
}

void LinkStream::Flush()
{
    uint8_t chunk[kReadChunk];
    while (!suspended_ && !dropped_ && tx_written_ < log_end_) {
        size_t n = (size_t)(log_end_ - tx_written_);
        if (n > sizeof(chunk))
            n = sizeof(chunk);
        LogCopy(tx_written_, chunk, n);
        size_t sent = 0;
        const sf::Socket::Status st = sock_.send(chunk, n, sent);
        tx_written_ += sent;
        if (st == sf::Socket::Status::Done)
            continue;
        if (st == sf::Socket::Status::Partial || st == sf::Socket::Status::NotReady)
            return; // the connection takes the rest later
        Lost();
        return;
    }
}

bool LinkStream::Send(const void* data, size_t size)
{
    if (dropped_)
        return false;
    LogAppend((const uint8_t*)data, size);
    // What has come in is taken first: a send to a peer that has closed the
    // connection is answered with a reset, and on Windows a reset throws
    // away what had arrived and was not read yet -- the peer's goodbye.
    ReadIn();
    Flush();
    // A backlog past half the log would soon lose bytes not yet sent: wait
    // for the connection to take them (a peer not reading at all).
    while (!suspended_ && !dropped_ && log_end_ - tx_written_ > kMaxReplayBytes / 2) {
        sf::sleep(sf::milliseconds(1));
        Flush();
    }
    return !dropped_;
}

bool LinkStream::SendPacket(const sf::Packet& packet)
{
    const uint32_t size = (uint32_t)packet.getDataSize();
    const uint8_t header[4] = { (uint8_t)(size >> 24), (uint8_t)(size >> 16),
                                (uint8_t)(size >> 8), (uint8_t)size };
    std::vector<uint8_t> bytes(sizeof(header) + size);
    memcpy(bytes.data(), header, sizeof(header));
    if (size)
        memcpy(bytes.data() + sizeof(header), packet.getData(), size);
    return Send(bytes.data(), bytes.size());
}

bool LinkStream::Pump()
{
    if (dropped_)
        return false;
    if (suspended_)
        return true;
    Flush();
    ReadIn();
    return !dropped_;
}

void LinkStream::ReadIn()
{
    if (!active_)
        return;
    uint8_t chunk[kReadChunk];
    while (!suspended_ && !dropped_) {
        size_t got = 0;
        const sf::Socket::Status st = sock_.receive(chunk, sizeof(chunk), got);
        if (st == sf::Socket::Status::Done && got > 0) {
            if (rx_off_ > 0 && rx_off_ == rx_.size()) {
                rx_.clear();
                rx_off_ = 0;
            }
            rx_.insert(rx_.end(), chunk, chunk + got);
            rx_total_ += got;
            if (got < sizeof(chunk))
                break;
            continue;
        }
        if (st == sf::Socket::Status::NotReady || st == sf::Socket::Status::Partial)
            break;
        Lost();
    }
}

void LinkStream::Consume(size_t size)
{
    rx_off_ += size;
    if (rx_off_ >= rx_.size()) {
        rx_.clear();
        rx_off_ = 0;
    } else if (rx_off_ > 4096 && rx_off_ * 2 > rx_.size()) {
        rx_.erase(rx_.begin(), rx_.begin() + (std::ptrdiff_t)rx_off_);
        rx_off_ = 0;
    }
}

LinkStream::Result LinkStream::Fill(size_t want, int timeout_ms)
{
    sf::Clock clock;
    for (;;) {
        if (Buffered() >= want)
            return Result::Ok;
        if (!Pump())
            return Result::Dropped;
        if (Buffered() >= want)
            return Result::Ok;
        if (suspended_)
            return Result::Suspended;
        const int left = timeout_ms - (int)clock.getElapsedTime().asMilliseconds();
        if (left <= 0)
            return Result::Timeout;
        sf::SocketSelector sel;
        sel.add(sock_);
        (void)sel.wait(sf::milliseconds(left));
    }
}

LinkStream::Result LinkStream::ReceivePacket(sf::Packet& packet)
{
    if (Buffered() < 4 && !Pump())
        return Result::Dropped;
    if (Buffered() >= 4) {
        const uint8_t* d = Data();
        const uint32_t size = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16)
            | ((uint32_t)d[2] << 8) | d[3];
        if (size > kMaxPacketBytes) {
            dropped_ = true;
            sock_.disconnect();
            return Result::Dropped;
        }
        if (Buffered() < 4 + (size_t)size) {
            if (!Pump())
                return Result::Dropped;
        }
        if (Buffered() >= 4 + (size_t)size) {
            packet.clear();
            if (size)
                packet.append(Data() + 4, size);
            Consume(4 + (size_t)size);
            return Result::Ok;
        }
    }
    return suspended_ ? Result::Suspended : Result::Timeout;
}

bool LinkStream::Wait(int timeout_ms)
{
    if (suspended_ || dropped_)
        return true;
    const uint64_t before = rx_total_;
    if (!Pump() || rx_total_ != before || suspended_)
        return true;
    if (timeout_ms <= 0)
        return false;
    sf::SocketSelector sel;
    sel.add(sock_);
    return sel.wait(sf::milliseconds(timeout_ms));
}

bool LinkStream::CanResumeFrom(uint64_t peer_rx_total) const
{
    return resumable_ && !dropped_ && peer_rx_total <= log_end_
        && peer_rx_total >= LogStart();
}

bool LinkStream::Resume(sf::TcpSocket&& sock, uint64_t peer_rx_total)
{
    if (!CanResumeFrom(peer_rx_total))
        return false;
    sock_ = std::move(sock);
    sock_.setBlocking(false);
    KeepAlive(sock_);
    suspended_ = false;
    tx_written_ = peer_rx_total;
    Flush();
    return !dropped_;
}
