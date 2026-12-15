#ifndef VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_
#define VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstddef>
#include <cstdint>
#include <vector>

#include "../../../../third_party/sfml/include/SFML/Network.hpp"

// One player's connection of a network link session, as a byte stream that
// can outlive the connection it runs on.
//
// Every byte of the session is numbered from its start, both ways. A stream
// keeps the last bytes it sent (up to kMaxReplayBytes), and counts the bytes
// it has received. When the connection drops, a stream both ends of which
// can resume (resumable) is not given up: it is suspended, the player
// connects again, the two ends tell each other how much of the session they
// have received, and each sends the other what it missed on the new
// connection (Resume). Above the stream nothing was lost: a frame is in
// flight a while longer, as over a slow network.
//
// The stream reads ahead into a buffer of its own, and callers take whole
// frames from it (Fill, Data, Consume), so a frame is never left half read
// by a drop or a timeout: the stream stays aligned on the frames.
//
// The socket runs non-blocking. What the connection does not take at once
// stays queued and goes out on the stream's next use; a queue grown past
// half the replay log is waited out, so nothing unsent is ever dropped from
// the log.
class LinkStream {
public:
    enum class Result {
        Ok,        // what was asked for is in
        Timeout,   // not yet
        Dropped,   // the connection is gone, and with it the session
        Suspended, // the connection is gone; the session waits to resume
    };

    sf::TcpSocket& socket() { return sock_; }

    // A new session on the socket as it is: the counts and buffers start
    // over. resumable says both ends can resume a dropped connection;
    // otherwise a drop is reported as Dropped.
    void Begin(bool resumable);
    // Lets the connection go and forgets the session. With linger_ms, what
    // is still to be sent goes first, and the connection is closed the
    // orderly way, taking in (and dropping) what the peer still sends for
    // as long: a socket closed with bytes unread is reset, and a reset
    // throws away what the peer had not read yet -- the goodbye.
    void Close(int linger_ms = 0);

    bool resumable() const { return resumable_; }
    // Dropped, waiting for Resume.
    bool suspended() const { return suspended_; }
    // Dropped for good (not resumable).
    bool dropped() const { return dropped_; }
    // In a session (Begin, until Close).
    bool active() const { return active_; }

    // Queues bytes for the peer and writes what the connection takes. False
    // once the session is lost (dropped); a suspended stream queues them
    // for after the resume.
    bool Send(const void* data, size_t size);
    // A packet in SFML's wire format (a 32-bit big-endian length, then the
    // data), which a peer's sf::TcpSocket::receive(Packet&) reads.
    bool SendPacket(const sf::Packet& packet);

    // Takes in what has arrived, without waiting, and writes what is
    // queued. False once the session is lost.
    bool Pump();
    size_t Buffered() const { return rx_.size() - rx_off_; }
    const uint8_t* Data() const { return rx_.data() + rx_off_; }
    void Consume(size_t size);

    // Until `want` bytes are buffered, at most timeout_ms (0: just a look).
    Result Fill(size_t want, int timeout_ms);
    // One whole packet (see SendPacket), without waiting.
    Result ReceivePacket(sf::Packet& packet);
    // Waits at most timeout_ms for something new to read; true when
    // something came in or the stream is no longer readable (lost or
    // suspended), so the caller looks at once. What was buffered already
    // does not count: a caller waits for the rest of a frame.
    bool Wait(int timeout_ms);

    // Bytes received in this session, over every connection.
    uint64_t rx_total() const { return rx_total_; }
    // Whether the peer, having received peer_rx_total bytes of the session,
    // can be sent what it missed: they must all still be in the log.
    bool CanResumeFrom(uint64_t peer_rx_total) const;
    // Carries on on a new connection to the same peer: replaces the dropped
    // (or half-open) one, and sends again everything past peer_rx_total.
    bool Resume(sf::TcpSocket&& sock, uint64_t peer_rx_total);

#if defined(__WXRETRO68__) || defined(macintosh)
    static constexpr size_t kMaxReplayBytes = 256 * 1024;
#else
    static constexpr size_t kMaxReplayBytes = 4 * 1024 * 1024;
#endif

private:
    void Flush();
    void Lost();
    // Takes in what the connection has, without waiting.
    void ReadIn();
    void LogAppend(const uint8_t* data, size_t size);
    size_t LogCopy(uint64_t from, uint8_t* out, size_t size) const;
    uint64_t LogStart() const { return log_end_ - log_size_; }

    sf::TcpSocket sock_;
    bool active_ = false;
    bool resumable_ = false;
    bool suspended_ = false;
    bool dropped_ = false;

    // The replay log: a ring holding the session's last log_size_ bytes
    // sent, ending at byte log_end_ (== tx_total).
    std::vector<uint8_t> log_;
    uint64_t log_end_ = 0;
    size_t log_size_ = 0;
    // Bytes of the session written to the current connection.
    uint64_t tx_written_ = 0;

    std::vector<uint8_t> rx_;
    size_t rx_off_ = 0;
    uint64_t rx_total_ = 0;
};

#endif  // VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_
