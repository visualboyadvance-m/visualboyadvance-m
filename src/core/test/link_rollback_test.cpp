// The rollback link's protocol (LinkRollback, doc/link-rollback.md): two of
// them over a loopback connection, each with a console of its own whose
// "game" is a few lines here. Now and then a player sends what cannot be
// guessed, and it moves the transfers after it, so the sides keep going
// back. Each
// side runs a few frames at a time, a number the seed picks, which is the
// link's delay. In the end both must hold the same history, without either
// having waited for good.
//
// Everything here happens on the grid the link starts its transfers on
// (1024 ticks), a frame's end included, where a game's frame falls on it
// about once in a thousand.

// Before what brings windows.h: it has winsock2.h.
#include "link_latency_proxy.h"

#include "core/gba/internal/gbaLinkStream.h"
#include "core/gba/internal/linkRollback.h"
#include "core/base/rollback.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "core/base/system.h"
#include "core/gba/gba.h"

struct CoreOptions coreOptions;

namespace {

constexpr int kGrid = 1024;
constexpr int kFrameSteps = 274;
constexpr uint32_t kSiomulti0 = 0x120, kSiomulti1 = 0x122, kSiocnt = 0x128, kSiodata = 0x12a;

uint32_t Hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

// The game's memory: in the console's, so that going back restores it.
struct GameState {
    uint32_t steps;     // run so far
    uint32_t wait;      // master: steps to the next transfer
    uint32_t busy;      // a transfer was in progress a step ago
    uint32_t transfers; // seen complete
    uint32_t history;   // hash of all the words of them
};

struct Side {
    EmulatorHost host;
    std::unique_ptr<GBA> gba;
    LinkStream stream;
    std::unique_ptr<LinkRollback> link;
    int player = 0;
    uint32_t seed = 0;
    uint32_t last_step = 0; // no transfer is started from there on

    GameState& state() { return *reinterpret_cast<GameState*>(gba->g_workRAM); }
    uint16_t io(uint32_t at) const { return (uint16_t)(gba->g_ioMem[at] | gba->g_ioMem[at + 1] << 8); }
    void set_io(uint32_t at, uint16_t v)
    {
        gba->g_ioMem[at] = (uint8_t)v;
        gba->g_ioMem[at + 1] = (uint8_t)(v >> 8);
    }

    void Load(int p, uint32_t s, uint32_t last)
    {
        player = p;
        seed = s;
        last_step = last;
        gba.reset(new GBA(&host));
        std::vector<char> rom(0x400, 0);
        ASSERT_TRUE(gba->CPULoadRomData(rom.data(), (int)rom.size()));
        gba->CPUInit("", false);
        gba->CPUReset();
        memset(gba->g_workRAM, 0, sizeof(GameState));
        set_io(0x134, 0);
        set_io(kSiocnt, 0x2003);
        set_io(kSiodata, 0);
    }

    // The word this side sends next: 0, or now and then the buttons, which
    // the other side cannot know.
    void NextWord()
    {
        const uint32_t buttons = Hash(seed + state().steps / kFrameSteps);
        set_io(kSiodata, buttons % 12 ? 0 : (uint16_t)(buttons >> 16));
    }

    void RunFrame()
    {
        for (int i = 0; i < kFrameSteps; i++) {
            GameState& g = state();
            g.steps++;
            link->Update(*gba, kGrid);
            const bool busy = io(kSiocnt) & 0x80;
            if (g.busy && !busy) {
                g.transfers++;
                g.history = Hash(g.history ^ (io(kSiomulti0) << 16 | io(kSiomulti1)));
                NextWord();
                // The next one's time depends on the words so far: in the
                // next steps, or about where a frame ends.
                const uint32_t h = Hash(g.history), left = kFrameSteps - g.steps % kFrameSteps;
                g.wait = h % 3 ? 20 + (h >> 8) % 80 : left + (h >> 8) % 4;
            }
            g.busy = busy;
            if (player == 0 && !busy) {
                if (g.wait) {
                    g.wait--;
                } else if (g.steps < last_step) {
                    link->Start(*gba, 0x6083);
                    g.busy = true;
                }
            }
        }
    }
};

class LinkRollbackTest : public ::testing::TestWithParam<uint32_t> {};

TEST_P(LinkRollbackTest, BothSidesEndWithTheSameHistory)
{
    constexpr int kFrames = 600, kIdleFrames = 40;
    const uint32_t seed = GetParam();
    const sf::IpAddress loopback(127, 0, 0, 1);
    Side side[2];
    sf::TcpListener listener;
    ASSERT_EQ(listener.listen(0, loopback), sf::Socket::Status::Done);
    ASSERT_EQ(side[1].stream.socket().connect(loopback, listener.getLocalPort(), sf::seconds(5)),
        sf::Socket::Status::Done);
    ASSERT_EQ(listener.accept(side[0].stream.socket()), sf::Socket::Status::Done);
    for (int p = 0; p < 2; p++) {
        side[p].Load(p, Hash(seed * 2 + p), kFrames * kFrameSteps);
        side[p].stream.Begin(false);
        side[p].link = std::make_unique<LinkRollback>(p, side[p].stream);
    }

    std::mt19937 turns(seed);
    int stuck = 0;
    int64_t frames = 0;
    const int64_t goal = kFrames + kIdleFrames;
    while (side[0].link->stats().frames < goal || side[1].link->stats().frames < goal) {
        for (Side& s : side) {
            const int64_t left = goal - s.link->stats().frames;
            // Done: a call still takes in what the other side has sent.
            const int run = (int)std::max<int64_t>(0, std::min<int64_t>(left, 1 + (int)(turns() % 3)));
            for (int i = 0; i < run; i++)
                ASSERT_TRUE(s.link->Frame(*s.gba, 0, [&](int) { s.RunFrame(); })) << s.link->why();
            if (!run)
                s.link->Idle(*s.gba, 1, [&](int) { s.RunFrame(); });
        }
        const int64_t now = side[0].link->stats().frames + side[1].link->stats().frames;
        stuck = now == frames ? stuck + 1 : 0;
        frames = now;
        ASSERT_LT(stuck, 20) << "both sides wait for the other: at frames " << side[0].link->stats().frames
                             << " and " << side[1].link->stats().frames;
    }
    // The last corrections.
    for (int i = 0; i < 20; i++)
        for (Side& s : side)
            s.link->Idle(*s.gba, 1, [&](int) { s.RunFrame(); });

    EXPECT_GT(side[0].link->stats().rollbacks, 20);
    EXPECT_GT(side[1].link->stats().rollbacks, 20);
    EXPECT_GT(side[0].state().transfers, 500u);
    EXPECT_EQ(side[0].state().transfers, side[1].state().transfers);
    EXPECT_EQ(side[0].state().history, side[1].state().history);
}

// A state the player loads in the middle of a session stays loaded: going
// back to before it and running on comes through it again.
TEST(LinkRollbackHistoryTest, GoingBackKeepsWhatTheFrontendChanged)
{
    Side side;
    side.Load(0, 1, 0);
    RollbackHistory history(*side.gba, 16);
    auto run = [&] { side.state().steps++; };
    for (int frame = 0; frame < 10; frame++) {
        if (frame == 6) {
            side.state().steps = 1000;
            side.gba->emuChanged();
        }
        ASSERT_TRUE(history.BeginFrame(frame));
        run();
    }
    ASSERT_EQ(side.state().steps, 1004u);
    // Another history up to the change makes no difference after it...
    ASSERT_TRUE(history.Rollback(3, [&](int64_t frame) { side.state().steps += frame < 6 ? 100 : 1; }));
    EXPECT_EQ(side.state().steps, 1004u);
    // ...and one after it does.
    ASSERT_TRUE(history.Rollback(7, [&](int64_t) { side.state().steps += 10; }));
    EXPECT_EQ(side.state().steps, 1031u);
}

INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackTest, ::testing::Range(1u, 9u));

}  // namespace
