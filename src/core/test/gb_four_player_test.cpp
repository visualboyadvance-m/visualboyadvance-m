// The Game Boy's Four Player Adapter (core/gba/internal/gbFourPlayer.h)
// against the exchanges Pan Docs shows.

#include "core/gba/internal/gbFourPlayer.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "core/base/system.h"
#include "core/gb/gbCartData.h"

struct CoreOptions coreOptions;

namespace {

// Up to four games on an adapter each, as the links run them. A game answers
// each byte with the next of its packet, as they do.
struct Table {
    static constexpr int kPlayers = GbFourPlayerAdapter::kPlayers;
    GbFourPlayerPort port[kPlayers];
    bool listening[kPlayers] = {};
    std::vector<uint8_t> answers[kPlayers]; // to each byte of a packet
    uint8_t sb[kPlayers] = {};
    int64_t begun = 0;

    Table()
    {
        for (GbFourPlayerPort& p : port)
            p.Reset(0);
    }

    void Answer(int player, std::vector<uint8_t> packet)
    {
        listening[player] = true;
        answers[player] = std::move(packet);
    }
    void AnswerPings(int player, uint8_t rate, uint8_t size) { Answer(player, { 0x88, 0x88, rate, size }); }

    // The next packet, as each player gets it.
    std::vector<std::vector<uint8_t>> Packet()
    {
        std::vector<std::vector<uint8_t>> got(kPlayers);
        if (port[0].NeedsReplies()) {
            GbFourPlayerReply replies[kPlayers];
            for (int i = 0; i < kPlayers; i++)
                replies[i] = port[i].reply;
            for (GbFourPlayerPort& p : port)
                p.TakeReplies(replies);
        }
        begun = port[0].start;
        const int bytes = port[0].adapter.Bytes();
        for (int k = 0; k < bytes; k++) {
            for (int i = 0; i < kPlayers; i++) {
                uint8_t b;
                EXPECT_EQ(port[i].Clock(i, listening[i], sb[i], &b), k == bytes - 1);
                got[i].push_back(b);
                sb[i] = k < (int)answers[i].size() ? answers[i][k] : 0;
            }
        }
        return got;
    }
    std::vector<uint8_t> PacketOf(int player) { return Packet()[player]; }
};

using Bytes = std::vector<uint8_t>;

TEST(GbFourPlayerTest, PingsTellWhoIsThere)
{
    Table t;
    EXPECT_EQ(t.PacketOf(0), (Bytes{ 0xfe, 0x01, 0x01, 0x01 }));
    t.AnswerPings(0, 0x10, 1);
    t.Packet();
    EXPECT_EQ(t.PacketOf(0), (Bytes{ 0xfe, 0x11, 0x11, 0x11 }));
    t.AnswerPings(2, 0x10, 1);
    t.Packet();
    const auto got = t.Packet();
    EXPECT_EQ(got[0], (Bytes{ 0xfe, 0x51, 0x51, 0x51 }));
    EXPECT_EQ(got[1], (Bytes{ 0xfe, 0x52, 0x52, 0x52 }));
    EXPECT_EQ(got[2], (Bytes{ 0xfe, 0x53, 0x53, 0x53 }));
    EXPECT_EQ(got[3], (Bytes{ 0xfe, 0x54, 0x54, 0x54 }));
    // One that stops answering is gone.
    t.listening[0] = false;
    t.Packet();
    EXPECT_EQ(t.PacketOf(2), (Bytes{ 0xfe, 0x43, 0x43, 0x43 }));
}

TEST(GbFourPlayerTest, DataGoesToEveryoneAPacketLater)
{
    Table t;
    for (int i : { 0, 1, 3 })
        t.AnswerPings(i, 0x10, 2);
    for (int i = 0; i < 4; i++)
        t.Packet();
    // Anyone may start; the others go on answering the pings.
    t.Answer(1, { 0xaa, 0xaa, 0xaa, 0xaa });
    EXPECT_EQ(t.PacketOf(0), (Bytes{ 0xfe, 0xb1, 0xb1, 0xb1 }));
    for (int i : { 0, 1, 3 })
        t.Answer(i, {});
    EXPECT_EQ(t.PacketOf(3), (Bytes{ 0xcc, 0xcc, 0xcc, 0xcc }));
    auto send = [&t](uint8_t n) {
        for (int i : { 0, 1, 3 })
            t.Answer(i, { (uint8_t)(n + i), (uint8_t)(n + i + 0x80) });
    };
    send(0x10);
    EXPECT_EQ(t.PacketOf(0).size(), 8u); // of no use, says Pan Docs
    send(0x20);
    for (const Bytes& got : t.Packet())
        EXPECT_EQ(got, (Bytes{ 0x10, 0x90, 0x11, 0x91, 0, 0, 0x13, 0x93 }));
    EXPECT_EQ(t.PacketOf(0), (Bytes{ 0x20, 0xa0, 0x21, 0xa1, 0, 0, 0x23, 0xa3 }));

    // $FF, three times at least, for the pings again. Two are data.
    t.Answer(3, { 0xff, 0xff });
    t.Packet();
    EXPECT_EQ(t.PacketOf(1), (Bytes{ 0x20, 0xa0, 0x21, 0xa1, 0, 0, 0xff, 0xff }));
    t.Answer(3, Bytes(8, 0xff));
    t.Packet();
    for (int i : { 0, 1, 3 })
        t.AnswerPings(i, 0x10, 2);
    EXPECT_EQ(t.PacketOf(1), Bytes(8, 0xff));
    EXPECT_EQ(t.PacketOf(1), (Bytes{ 0xfe, 0x02, 0x02, 0x02 }));
    EXPECT_EQ(t.PacketOf(1), (Bytes{ 0xfe, 0xb2, 0xb2, 0xb2 }));
}

TEST(GbFourPlayerTest, KnowsTheGamesByTitle)
{
    for (const char* title : { "F1RACE", "WAVERACE", "JANSHIRO", "JANSHIRO2", "FACEBALL 2000   ",
             " - TRUMP BOY2 - ", "F1 POLE POSITION", "F1 POLE POSITION01" })
        EXPECT_TRUE(gbCartData::IsFourPlayerAdapterTitle(title)) << title;
    for (const char* title : { "", "   ", "TETRIS", "PM_CRYSTAL", "F1RACE2", "F1RAC", "JANSHIRO3", "f1race" })
        EXPECT_FALSE(gbCartData::IsFourPlayerAdapterTitle(title)) << title;
}

double Ms(int64_t ticks) { return ticks * 1000.0 / GbFourPlayerAdapter::kTicksPerSecond; }

TEST(GbFourPlayerTest, KeepsThePaceAskedFor)
{
    GbFourPlayerAdapter a;
    a.Reset();
    EXPECT_NEAR(Ms(a.Period()), 17, 0.01);
    EXPECT_NEAR(Ms(a.ByteEnd(3)), 4.77, 0.01);
    a.rate = 0x2f; // a ping's low digit only
    EXPECT_NEAR(Ms(a.Period()), 32, 0.01);
    EXPECT_NEAR(Ms(a.ByteEnd(3)), 4.77, 0.01);
    a.phase = GbFourPlayerAdapter::kData;
    a.size = 4;
    a.rate = 0x28; // F-1 Race's
    EXPECT_NEAR(Ms(a.Period()), 25, 0.01);
    EXPECT_NEAR(Ms(a.ByteEnd(1) - a.ByteEnd(0)), 0.128 + 0.887 + 0.212, 0.001);
    a.rate = 0xf0; // the bytes take longer than that
    EXPECT_NEAR(Ms(a.Period()), 41.6, 1);
}

}  // namespace
