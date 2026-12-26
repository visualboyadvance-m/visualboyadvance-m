#ifndef VBAM_CORE_GBA_INTERNAL_GBFOURPLAYER_H_
#define VBAM_CORE_GBA_INTERNAL_GBFOURPLAYER_H_

// The Four Player Adapter (DMG-07) for the Game Boy's link port, by Pan
// Docs' "4-Player Adapter" (https://gbdev.io/pandocs/Four_Player_Adapter.html)
// and what F-1 Race does with it.
//
// The adapter clocks every transfer, at its own pace, and the Game Boys only
// ever listen. It sends packets: while the players come together, "pings",
// which each answers with its presence, the pace and the size it wants; once
// one of them asks for it, data packets, each with what every player sent
// during the one before.
//
// What a player sends therefore changes nothing for anyone before the next
// packet. The adapter is kept so: each console's link runs one of its own
// (GbFourPlayerPort), all of them come out the same, and the links only have
// to bring every player's reply to a packet to all of them, once a packet:
// linkRollbackGB4.h, and the same-machine link in gbaLink.cpp.
//
// Plain data throughout, for the rollback link's snapshots and the
// same-machine link's shared memory.

#include <cstdint>

// What a player sent during a packet, as far as it matters.
struct GbFourPlayerReply {
    // To a ping: two acknowledgements, the rate, and the size, which comes
    // with the next packet's first byte and so is the last ping's. To a data
    // packet: its data.
    uint8_t data[4];
    uint8_t restart; // it asks for the pings again

    bool operator==(const GbFourPlayerReply& other) const;
    bool operator!=(const GbFourPlayerReply& other) const { return !(*this == other); }
};

struct GbFourPlayerAdapter {
    static constexpr int kPlayers = 4;
    static constexpr int kMaxBytes = 16;
    // The clock all this is in, as the rollback link's: 16.78 MHz.
    static constexpr int64_t kTicksPerSecond = 16777216;

    enum Phase : uint8_t {
        kPing,
        kStart,   // the pings are over: $CC
        kData,
        kRestart, // the data packets are over: $FF
    };

    // Powers on.
    void Reset();

    // The packet being sent: its bytes, the one that goes to `player` (0 to
    // 3) at a place, when the last bit of it is through after the packet's
    // start, and when the next packet starts.
    int Bytes() const;
    uint8_t Byte(int player, int place) const;
    int64_t ByteEnd(int place) const;
    int64_t Period() const;

    // What a player's bytes during this packet come to.
    GbFourPlayerReply Reply(const uint8_t (&sent)[kMaxBytes]) const;
    // On to the next packet, by what the players sent during this one.
    void Next(const GbFourPlayerReply (&replies)[kPlayers]);

    uint8_t phase;
    uint8_t connected; // bits, by player
    uint8_t rate;
    uint8_t size;                // a player's bytes in a data packet, 1 to 4
    uint8_t data[kPlayers][4];   // of the packet being sent
};

// A console's end of it: the adapter, and how far through its packet it is.
struct GbFourPlayerPort {
    void Reset(int64_t now);

    // When the next byte is through. Before the first of a packet, the
    // replies to the one before must be in: NeedsReplies().
    int64_t NextByte() const;
    bool NeedsReplies() const { return place == adapter.Bytes(); }
    void TakeReplies(const GbFourPlayerReply (&replies)[GbFourPlayerAdapter::kPlayers]);
    // The same, with the adapter another console has moved on already.
    void TakeAdapter(const GbFourPlayerAdapter& next);

    // The byte goes over: the console's, if it is listening, for the
    // adapter's. True after the last of a packet, whose reply is then
    // `reply`.
    bool Clock(int player, bool listening, uint8_t byte, uint8_t* received);

    GbFourPlayerAdapter adapter;
    GbFourPlayerReply reply;
    uint8_t sent[GbFourPlayerAdapter::kMaxBytes];
    int32_t place;
    int64_t start;    // of the packet
    int64_t last_end; // when its last byte was through
};

#endif  // VBAM_CORE_GBA_INTERNAL_GBFOURPLAYER_H_
