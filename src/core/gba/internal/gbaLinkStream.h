#ifndef VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_
#define VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_

#if defined(NO_LINK)
#error "This file should not be included with NO_LINK."
#endif  // defined(NO_LINK)

#include <cstddef>
#include <cstdint>
#include <map>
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
class LinkStream;

// A session's datagrams: the same bytes its streams carry, sent a second
// time over UDP, each datagram with the last few sends again.
//
// TCP delivers in order: one lost packet holds back everything sent after
// it until it has been sent again, a round trip and more later. Over a
// path that loses a packet in a hundred, a link that sends a hundred a
// second stands still a third of the time. A datagram is on its own: the
// one after a lost one brings what that had, a few milliseconds later. A
// stream takes each byte from whichever brings it first, by its number in
// the session, so nothing depends on the datagrams: where they do not get
// through (no port forwarded for them, a peer without them) the connection
// carries the session as before.
//
// One socket serves all of a session's streams: the server's is bound to
// the link's port, a client's to any, and a server learns where a player's
// datagrams go from where that player's come from.
class LinkDatagrams {
public:
    // A server's: bound to the link's port, on the address it listens on.
    // False when it cannot be.
    bool Open(uint16_t port, sf::IpAddress address);
    // A client's: not bound until its first datagram goes, to any port (a
    // socket bound by name makes a firewall ask about the program).
    void OpenUnbound();
    void Close();
    bool open() const { return open_; }
    uint16_t port() const { return open_ ? sock_.getLocalPort() : 0; }
    // Takes in what has come, for all the streams.
    void Poll();
    sf::UdpSocket& socket() { return sock_; }

    // For tests: every nth datagram sent is not (0: none).
    void set_test_loss(int nth) { test_loss_ = nth; }

    static constexpr size_t kHeaderBytes = 4 + 8 + 1 + 1 + 8;
    // A datagram's data: with the header, well inside any path's packet.
    static constexpr size_t kMaxData = 1024;

private:
    friend class LinkStream;
    void Add(LinkStream* stream);
    void Remove(LinkStream* stream);
    void SendTo(const uint8_t* data, size_t size, sf::IpAddress address, uint16_t port);

    sf::UdpSocket sock_;
    bool open_ = false;
    std::vector<LinkStream*> streams_;
    int test_loss_ = 0;
    uint64_t test_sent_ = 0;
};

class LinkStream {
public:
    ~LinkStream();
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

    // The connection counts as lost once what was sent has gone unanswered
    // by the peer's system for so long, where this system can tell. The
    // keepalive only looks at a connection with nothing on its way, and
    // the system by itself goes on trying for minutes. A peer that has
    // stopped (paused, a dialog) is not lost, as its system answers, but
    // for one sent so much that it takes no more: only for a session that
    // sends a stopped peer next to nothing.
    void GiveUpAfter(int seconds);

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

    // Sends and takes the session's bytes as datagrams too (see
    // LinkDatagrams), from Begin on. key is the session's, the same at both
    // ends; mine and peer are the two players' numbers. A client gives the
    // server's address and port; a server gives none and answers to where
    // the player's datagrams come from.
    void SetDatagrams(LinkDatagrams* datagrams, uint64_t key, uint8_t mine, uint8_t peer,
        const sf::IpAddress* address = nullptr, uint16_t port = 0);
    // Datagrams sent, the session's bytes that came by datagram first, and
    // the datagrams that had to wait for bytes missing before them.
    uint64_t datagrams_sent() const { return dg_sent_; }
    uint64_t datagram_bytes() const { return dg_bytes_; }
    uint64_t datagram_gaps() const { return dg_gaps_; }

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
    uint64_t skip_ = 0; // what is left of a packet to pass over
    int test_junk_ = 0, test_sends_ = 0;
    uint64_t rx_total_ = 0;
    // The session's byte the connection brings next: behind rx_total_ by
    // what the datagrams brought first, which is skipped as it comes.
    uint64_t tcp_rx_ = 0;

    friend class LinkDatagrams;
    void SendDatagram(size_t newest);
    void TakeDatagram(uint64_t offset, const uint8_t* data, size_t size, sf::IpAddress address, uint16_t port);
    void TakeAhead();
    // Datagrams' bytes past the ones this end has (a datagram too many was
    // lost, or a send too long for one came between), by their place in the
    // session: taken once the connection has brought what is missing.
    // Without them the stream would stay behind for good, every datagram
    // after the gap being past it too.
    std::map<uint64_t, std::vector<uint8_t>> dg_ahead_;
    size_t dg_ahead_bytes_ = 0;
    LinkDatagrams* datagrams_ = nullptr;
    uint64_t dg_key_ = 0;
    uint8_t dg_mine_ = 0, dg_peer_ = 0;
    bool dg_addressed_ = false;
    sf::IpAddress dg_address_{0};
    uint16_t dg_port_ = 0;
    // Where the last sends began: a datagram goes back that far.
    static constexpr int kDatagramSends = 4;
    uint64_t dg_marks_[kDatagramSends] = {};
    // Whether the peer's datagrams come, and when one last did or was last
    // tried for: a peer that sends none is not sent any, but for a try now
    // and then.
    bool dg_heard_ = false;
    sf::Clock dg_clock_;
    bool dg_trying_ = true;
    uint64_t dg_sent_ = 0, dg_bytes_ = 0, dg_gaps_ = 0;
};

#endif  // VBAM_CORE_GBA_INTERNAL_GBALINKSTREAM_H_
