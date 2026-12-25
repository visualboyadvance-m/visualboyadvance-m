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

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {

// How much is read from the socket at a time.
constexpr size_t kReadChunk = 4096;
// The longest SFML packet taken: anything longer is not one of ours, and is
// passed over as it comes in.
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

void SetGiveUp(sf::TcpSocket& sock, int seconds)
{
    const sf::SocketHandle fd = sock.getNativeHandle();
#if defined(_WIN32)
    if (fd == INVALID_SOCKET)
        return;
    constexpr int kTcpMaxRt = 5; // TCP_MAXRT, in seconds (Vista on)
    DWORD value = (DWORD)seconds;
    setsockopt(fd, IPPROTO_TCP, kTcpMaxRt, (const char*)&value, sizeof(value));
#elif defined(TCP_USER_TIMEOUT) // Linux
    if (fd < 0)
        return;
    unsigned value = (unsigned)seconds * 1000;
    setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, (const char*)&value, sizeof(value));
#elif defined(TCP_RXT_CONNDROPTIME) // macOS
    if (fd < 0)
        return;
    int value = seconds;
    setsockopt(fd, IPPROTO_TCP, TCP_RXT_CONNDROPTIME, (const char*)&value, sizeof(value));
#else
    (void)fd;
    (void)seconds;
#endif
}

// A datagram: "VBLD", the session's key, the sender's and the receiver's
// player numbers, the number in the session of its first byte, and bytes.
constexpr uint8_t kDatagramMagic[4] = { 'V', 'B', 'L', 'D' };
// A peer whose datagrams do not come is sent them this long, then tried
// again for a tenth as long after as long again without.
constexpr int kDatagramTryMs = 5000;
// How much of datagrams that came ahead of their turn is kept.
constexpr size_t kMaxAheadBytes = 256 * 1024;

void PutBE64(uint8_t* out, uint64_t v)
{
    for (int i = 0; i < 8; i++)
        out[i] = (uint8_t)(v >> (56 - 8 * i));
}

uint64_t GetBE64(const uint8_t* in)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; i++)
        v = (v << 8) | in[i];
    return v;
}

}  // namespace

bool LinkDatagrams::Open(uint16_t port, sf::IpAddress address)
{
    Close();
    sock_.setBlocking(false);
    if (sock_.bind(port, address) != sf::Socket::Status::Done) {
        sock_.unbind();
        return false;
    }
    open_ = true;
    return true;
}

void LinkDatagrams::OpenUnbound()
{
    Close();
    sock_.setBlocking(false);
    open_ = true;
}

void LinkDatagrams::Close()
{
    if (open_)
        sock_.unbind();
    open_ = false;
}

void LinkDatagrams::Add(LinkStream* stream)
{
    Remove(stream);
    streams_.push_back(stream);
}

void LinkDatagrams::Remove(LinkStream* stream)
{
    for (size_t i = 0; i < streams_.size(); i++) {
        if (streams_[i] == stream) {
            streams_.erase(streams_.begin() + (std::ptrdiff_t)i);
            return;
        }
    }
}

void LinkDatagrams::SendTo(const uint8_t* data, size_t size, sf::IpAddress address, uint16_t port)
{
    if (!open_)
        return;
    if (test_loss_ > 0 && ++test_sent_ % (uint64_t)test_loss_ == 0)
        return;
    // One that does not go is one lost.
    (void)sock_.send(data, size, address, port);
}

void LinkDatagrams::Poll()
{
    if (!open_)
        return;
    uint8_t buf[kHeaderBytes + kMaxData + 1];
    // Not without end: a flood must not hold the emulation.
    for (int n = 0; n < 256; n++) {
        size_t got = 0;
        nonstd::optional<sf::IpAddress> from;
        unsigned short port = 0;
        if (sock_.receive(buf, sizeof(buf), got, from, port) != sf::Socket::Status::Done)
            return;
        if (got <= kHeaderBytes || got > kHeaderBytes + kMaxData || !from
            || memcmp(buf, kDatagramMagic, sizeof(kDatagramMagic)) != 0)
            continue;
        const uint64_t key = GetBE64(buf + 4);
        const uint8_t sender = buf[12], receiver = buf[13];
        for (LinkStream* stream : streams_) {
            if (stream->dg_key_ == key && stream->dg_peer_ == sender && stream->dg_mine_ == receiver) {
                stream->TakeDatagram(GetBE64(buf + 14), buf + kHeaderBytes, got - kHeaderBytes, *from, port);
                break;
            }
        }
    }
}

LinkStream::~LinkStream()
{
    if (datagrams_)
        datagrams_->Remove(this);
}

void LinkStream::SetDatagrams(LinkDatagrams* datagrams, uint64_t key, uint8_t mine, uint8_t peer,
    const sf::IpAddress* address, uint16_t port)
{
    if (datagrams_)
        datagrams_->Remove(this);
    datagrams_ = datagrams && key ? datagrams : nullptr;
    dg_key_ = key;
    dg_mine_ = mine;
    dg_peer_ = peer;
    dg_addressed_ = address != nullptr;
    if (address)
        dg_address_ = *address;
    dg_port_ = port;
    dg_heard_ = false;
    dg_trying_ = true;
    dg_clock_.restart();
    if (datagrams_)
        datagrams_->Add(this);
}

void LinkStream::SendDatagram(size_t newest)
{
    // Where the last sends began, this one's last.
    for (int i = 0; i + 1 < kDatagramSends; i++)
        dg_marks_[i] = dg_marks_[i + 1];
    dg_marks_[kDatagramSends - 1] = log_end_ - newest;
    if (!datagrams_ || !datagrams_->open() || !dg_addressed_ || suspended_ || dropped_
        || newest > LinkDatagrams::kMaxData)
        return;
    if (!dg_heard_) {
        // None of the peer's has come: it may have none, or they do not get
        // through.
        const int ms = dg_clock_.getElapsedTime().asMilliseconds();
        if (dg_trying_ ? ms >= kDatagramTryMs : ms >= kDatagramTryMs * 10) {
            dg_trying_ = !dg_trying_;
            dg_clock_.restart();
        }
        if (!dg_trying_)
            return;
    }
    // This send, and as many of those before as fit.
    uint64_t from = log_end_ - newest;
    for (int i = kDatagramSends - 2; i >= 0; i--) {
        if (dg_marks_[i] > from || dg_marks_[i] < LogStart() || log_end_ - dg_marks_[i] > LinkDatagrams::kMaxData)
            break;
        from = dg_marks_[i];
    }
    uint8_t buf[LinkDatagrams::kHeaderBytes + LinkDatagrams::kMaxData];
    memcpy(buf, kDatagramMagic, sizeof(kDatagramMagic));
    PutBE64(buf + 4, dg_key_);
    buf[12] = dg_mine_;
    buf[13] = dg_peer_;
    PutBE64(buf + 14, from);
    const size_t size = LogCopy(from, buf + LinkDatagrams::kHeaderBytes, (size_t)(log_end_ - from));
    datagrams_->SendTo(buf, LinkDatagrams::kHeaderBytes + size, dg_address_, dg_port_);
    dg_sent_++;
}

void LinkStream::TakeDatagram(uint64_t offset, const uint8_t* data, size_t size, sf::IpAddress address,
    uint16_t port)
{
    // Not while the connection is being resumed: the two ends have told
    // each other how much they have, and the new connection starts there.
    if (!active_ || suspended_ || dropped_)
        return;
    // Bytes of this session, by their place in it: those of another (a
    // key guessed, a datagram from before a restart) would be past it.
    if (offset > rx_total_) {
        dg_gaps_++;
        if (offset - rx_total_ <= kMaxAheadBytes && dg_ahead_bytes_ + size <= kMaxAheadBytes) {
            std::vector<uint8_t>& held = dg_ahead_[offset];
            if (held.size() < size) {
                dg_ahead_bytes_ += size - held.size();
                held.assign(data, data + size);
            }
        }
        return;
    }
    // The player's datagrams come from here now (a server's stream; a
    // client's keeps the server's address, and takes what has its key).
    dg_heard_ = true;
    if (dg_mine_ == 0) {
        dg_addressed_ = true;
        dg_address_ = address;
        dg_port_ = port;
    }
    const uint64_t have = rx_total_ - offset;
    if (have >= size)
        return;
    if (rx_off_ > 0 && rx_off_ == rx_.size()) {
        rx_.clear();
        rx_off_ = 0;
    }
    rx_.insert(rx_.end(), data + have, data + size);
    rx_total_ += size - have;
    dg_bytes_ += size - have;
    TakeAhead();
}

void LinkStream::TakeAhead()
{
    while (!dg_ahead_.empty() && dg_ahead_.begin()->first <= rx_total_) {
        const auto it = dg_ahead_.begin();
        const std::vector<uint8_t>& held = it->second;
        const uint64_t have = rx_total_ - it->first;
        if (have < held.size()) {
            rx_.insert(rx_.end(), held.begin() + (std::ptrdiff_t)have, held.end());
            rx_total_ += held.size() - have;
            dg_bytes_ += held.size() - have;
        }
        dg_ahead_bytes_ -= held.size();
        dg_ahead_.erase(it);
    }
}

void LinkStream::Begin(bool resumable)
{
    active_ = true;
    resumable_ = resumable;
    skip_ = 0;
    // VBAM_LINK_TEST_JUNK=N in the environment: every Nth send comes with
    // bytes that are no message, which the peer has to pass over.
    const char* junk = getenv("VBAM_LINK_TEST_JUNK");
    test_junk_ = junk ? atoi(junk) : 0;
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
    tcp_rx_ = 0;
    dg_ahead_.clear();
    dg_ahead_bytes_ = 0;
    for (uint64_t& mark : dg_marks_)
        mark = 0;
    dg_sent_ = dg_bytes_ = dg_gaps_ = 0;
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
    tcp_rx_ = 0;
    dg_ahead_.clear();
    dg_ahead_bytes_ = 0;
    SetDatagrams(nullptr, 0, 0, 0);
}

void LinkStream::Lost()
{
    sock_.disconnect();
    dg_ahead_.clear();
    dg_ahead_bytes_ = 0;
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

void LinkStream::GiveUpAfter(int seconds)
{
    SetGiveUp(sock_, seconds);
}

bool LinkStream::Send(const void* data, size_t size)
{
    if (dropped_)
        return false;
    if (test_junk_ > 0 && ++test_sends_ % test_junk_ == 0) {
        // As a packet, one that is none of the link's; to the links without
        // packets, 68 bytes that begin no message of theirs.
        uint8_t junk[68];
        memset(junk, 0xff, sizeof(junk));
        junk[0] = junk[1] = junk[2] = 0;
        junk[3] = sizeof(junk) - 4;
        LogAppend(junk, sizeof(junk));
        LogAppend((const uint8_t*)data, size);
        size += sizeof(junk);
    } else {
        LogAppend((const uint8_t*)data, size);
    }
    // What has come in is taken first: a send to a peer that has closed the
    // connection is answered with a reset, and on Windows a reset throws
    // away what had arrived and was not read yet -- the peer's goodbye.
    ReadIn();
    Flush();
    SendDatagram(size);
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
    if (datagrams_)
        datagrams_->Poll();
    uint8_t chunk[kReadChunk];
    while (!suspended_ && !dropped_) {
        size_t got = 0;
        const sf::Socket::Status st = sock_.receive(chunk, sizeof(chunk), got);
        if (st == sf::Socket::Status::Done && got > 0) {
            // What a datagram brought already is not taken again.
            const uint64_t have = rx_total_ - tcp_rx_;
            tcp_rx_ += got;
            if (have < got) {
                if (rx_off_ > 0 && rx_off_ == rx_.size()) {
                    rx_.clear();
                    rx_off_ = 0;
                }
                rx_.insert(rx_.end(), chunk + have, chunk + got);
                rx_total_ += got - have;
                TakeAhead();
            }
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
        if (datagrams_ && datagrams_->open())
            sel.add(datagrams_->socket());
        (void)sel.wait(sf::milliseconds(left));
    }
}

LinkStream::Result LinkStream::ReceivePacket(sf::Packet& packet)
{
    if (Buffered() < 4 && !Pump())
        return Result::Dropped;
    for (;;) {
        if (skip_ > 0) {
            // The rest of a packet that is none of ours.
            if (Buffered() == 0 && !Pump())
                return Result::Dropped;
            const size_t n = (size_t)std::min<uint64_t>(skip_, Buffered());
            Consume(n);
            skip_ -= n;
            if (skip_ > 0)
                break;
        }
        if (Buffered() < 4)
            break;
        const uint8_t* d = Data();
        const uint32_t size = ((uint32_t)d[0] << 24) | ((uint32_t)d[1] << 16)
            | ((uint32_t)d[2] << 8) | d[3];
        if (size > kMaxPacketBytes) {
            Consume(4);
            skip_ = size;
            continue;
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
        break;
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
    if (datagrams_ && datagrams_->open())
        sel.add(datagrams_->socket());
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
    // The peer sends from the count this end gave it, which is what it has.
    tcp_rx_ = rx_total_;
    Flush();
    return !dropped_;
}
