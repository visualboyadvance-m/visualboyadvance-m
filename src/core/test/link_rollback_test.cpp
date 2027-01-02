// The rollback link's protocol (LinkRollback, doc/link-rollback.md): two to
// four of them over loopback connections, each with a console of its own whose
// "game" is a few lines here. Now and then a player sends what cannot be
// guessed, and it moves the transfers after it, so the sides keep going
// back. Each
// side runs a few frames at a time, a number the seed picks, which is the
// link's delay. In the end all must hold the same history, without either
// having waited for good.
//
// Everything here happens on the grid the link starts its transfers on
// (1024 ticks), a frame's end included, where a game's frame falls on it
// about once in a thousand.
//
// The Game Boy's cable, its Four Player Adapter and the Wireless Adapter have a
// small game of their own each, further down.

// Before what brings windows.h: it has winsock2.h.
#include "link_latency_proxy.h"

#include "core/gba/internal/gbaLinkStream.h"
#include "core/gba/internal/linkRollbackCable.h"
#include "core/gba/internal/linkRollbackGB.h"
#include "core/gba/internal/linkRollbackGB4.h"
#include "core/gba/internal/linkRollbackRfu.h"
#include "core/base/rollback.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>
#include <random>
#include <tuple>
#include <vector>

#include "core/base/system.h"
#include "core/gba/gba.h"

struct CoreOptions coreOptions;

namespace {

constexpr int kGrid = 1024;
constexpr int kFrameSteps = 274;
// Built without optimisation, a side takes a second to run a window's frames
// again, and the CI's Mac ten minutes for a test: fewer frames there.
constexpr int Frames(int frames)
{
#ifdef NDEBUG
    return frames;
#else
    return frames / 3;
#endif
}
constexpr uint32_t kSiomulti0 = 0x120, kSiocnt = 0x128, kSiodata = 0x12a;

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

// A player's console, and its link's connections.
struct Console {
    EmulatorHost host;
    std::unique_ptr<GBA> gba;
    // The server's to each client; a client's one to the server.
    LinkStream stream[3];
    std::unique_ptr<LinkRollback> link;
    int player = 0;
    uint32_t seed = 0;
    int64_t last_frame = 0; // the game is quiet from there on

    virtual ~Console() = default;
    virtual void RunFrame() = 0;

    void LoadConsole(int p, uint32_t s, int64_t last)
    {
        player = p;
        seed = s;
        last_frame = last;
        gba.reset(new GBA(&host));
        std::vector<char> rom(0x400, 0);
        ASSERT_TRUE(gba->CPULoadRomData(rom.data(), (int)rom.size()));
        gba->CPUInit("", false);
        gba->CPUReset();
        memset(gba->g_workRAM, 0, 1024);
    }
};

// Connects the consoles, makes each its link and runs them for `frames`
// and some more, in which their games are quiet, a few frames at a time,
// until all of it is final.
// With a delay, what one sends is on its way that long: a loopback connection
// has it there at once on Linux (not on macOS), and then no side ever runs on
// while the other's answer is still to come.
void Play(const std::vector<Console*>& side, uint32_t seed, int frames,
    const std::function<std::unique_ptr<LinkRollback>(Console&, const std::vector<LinkStream*>&)>& make,
    int delay_ms = 0)
{
    // (What a wireless adapter sends is due up to 12 frames later.)
    constexpr int kIdleFrames = 40;
    // Nobody runs a frame for that long: they wait for each other. (Not a
    // number of turns: a slow computer takes a second to run its frames
    // again, and the two may have to several times over.)
    constexpr int kStuckSeconds = 30;
    const int players = (int)side.size();
    const sf::IpAddress loopback(127, 0, 0, 1);
    sf::TcpListener listener;
    ASSERT_EQ(listener.listen(0, loopback), sf::Socket::Status::Done);
    uint16_t port = listener.getLocalPort();
    LatencyProxy proxy;
    if (delay_ms) {
        sf::TcpListener unused;
        ASSERT_EQ(unused.listen(0, loopback), sf::Socket::Status::Done);
        port = unused.getLocalPort();
        unused.close();
        ASSERT_TRUE(proxy.Start(port, listener.getLocalPort(), (unsigned)delay_ms));
    }
    for (int p = 1; p < players; p++) {
        ASSERT_EQ(side[p]->stream[0].socket().connect(loopback, port, sf::seconds(5)),
            sf::Socket::Status::Done);
        ASSERT_EQ(listener.accept(side[0]->stream[p - 1].socket()), sf::Socket::Status::Done);
    }
    for (int p = 0; p < players; p++) {
        std::vector<LinkStream*> streams;
        for (int i = 0; i < (p ? 1 : players - 1); i++) {
            side[p]->stream[i].Begin(false);
            streams.push_back(&side[p]->stream[i]);
        }
        side[p]->link = make(*side[p], streams);
    }

    std::mt19937 turns(seed);
    sf::Clock stuck;
    int64_t ran = 0;
    const int64_t goal = frames + kIdleFrames;
    auto done = [&] {
        return std::all_of(side.begin(), side.end(), [&](Console* s) { return s->link->stats().final_frames >= goal; });
    };
    while (!done()) {
        int64_t now = 0;
        for (Console* s : side) {
            const int run = 1 + (int)(turns() % 3);
            for (int i = 0; i < run; i++)
                ASSERT_TRUE(s->link->Frame(*s->gba, 0, [&](int) { s->RunFrame(); })) << s->link->why();
            now += s->link->stats().frames;
        }
        if (now != ran)
            stuck.restart();
        ran = now;
        ASSERT_LT(stuck.getElapsedTime().asSeconds(), kStuckSeconds)
            << "the sides wait for each other: at frames " << side[0]->link->stats().frames
            << " and " << side[1]->link->stats().frames;
    }
    // No side took for final what still changed.
    for (Console* s : side)
        EXPECT_EQ(s->link->stats().late_changes, 0);
}

// The normal mode words: the first player's as it sent them, and another's as it
// got them.
struct NormalWords {
    uint32_t count;
    uint32_t word[1000];
};

struct Side : Console {
    LinkRollbackCable* cable = nullptr;
    // Six of every twenty transfers are normal mode ones.
    bool with_normal = false;

    bool IsNormal(uint32_t transfer) const { return with_normal && transfer % 20 >= 14; }
    NormalWords& normal() { return *reinterpret_cast<NormalWords*>(gba->g_workRAM + 0x1000); }

    GameState& state() { return *reinterpret_cast<GameState*>(gba->g_workRAM); }
    uint16_t io(uint32_t at) const { return (uint16_t)(gba->g_ioMem[at] | gba->g_ioMem[at + 1] << 8); }
    void set_io(uint32_t at, uint16_t v)
    {
        gba->g_ioMem[at] = (uint8_t)v;
        gba->g_ioMem[at + 1] = (uint8_t)(v >> 8);
    }

    void Load(int p, uint32_t s, int64_t last)
    {
        LoadConsole(p, s, last);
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

    // A transfer ended: a normal mode one, or the next is.
    void NormalNext(bool was_normal)
    {
        const bool is_normal = IsNormal(state().transfers);
        if (was_normal && player && normal().count < 1000)
            normal().word[normal().count++] = io(kSiomulti0) | (uint32_t)io(kSiomulti0 + 2) << 16;
        if (is_normal)
            cable->Start(*gba, player ? 0x5080 : 0x5001); // the others are ready
        else if (was_normal)
            cable->Start(*gba, 0x6003);
    }

    void StartNormal()
    {
        const uint32_t word = Hash(seed ^ state().steps);
        set_io(kSiomulti0, (uint16_t)word);
        set_io(kSiomulti0 + 2, (uint16_t)(word >> 16));
        cable->Start(*gba, state().transfers % 2 ? 0x5081 : 0x5083);
        if (normal().count < 1000)
            normal().word[normal().count++] = word;
        state().wait = 3;
    }

    void RunFrame() override
    {
        for (int i = 0; i < kFrameSteps; i++) {
            GameState& g = state();
            g.steps++;
            cable->Update(*gba, kGrid);
            // The CPU ends the master's own side of a normal mode transfer.
            if (player == 0 && g.busy && IsNormal(g.transfers) && !--g.wait)
                set_io(kSiocnt, io(kSiocnt) & ~0x80);
            const bool busy = io(kSiocnt) & 0x80;
            if (g.busy && !busy) {
                const bool was_normal = IsNormal(g.transfers);
                g.transfers++;
                for (int w = 0; w < 4 && !was_normal; w += 2)
                    g.history = Hash(g.history ^ (io(kSiomulti0 + w * 2) << 16 | io(kSiomulti0 + w * 2 + 2)));
                NextWord();
                // The next one's time depends on the words so far: in the
                // next steps, or about where a frame ends.
                const uint32_t h = Hash(g.history), left = kFrameSteps - g.steps % kFrameSteps;
                g.wait = h % 3 ? 20 + (h >> 8) % 80 : left + (h >> 8) % 4;
                NormalNext(was_normal);
            }
            g.busy = io(kSiocnt) & 0x80;
            if (player == 0 && !busy) {
                if (g.wait) {
                    g.wait--;
                } else if (g.steps < last_frame * kFrameSteps) {
                    if (IsNormal(g.transfers))
                        StartNormal();
                    else
                        cable->Start(*gba, 0x6083);
                    g.busy = true;
                }
            }
        }
    }
};

// The players, and a seed.
class LinkRollbackTest : public ::testing::TestWithParam<std::tuple<int, uint32_t>> {};

TEST_P(LinkRollbackTest, AllSidesEndWithTheSameHistory)
{
    const int players = std::get<0>(GetParam());
    const int kFrames = Frames(players == 2 ? 600 : 300);
    const uint32_t seed = std::get<1>(GetParam());
    std::vector<Side> side(players);
    std::vector<Console*> consoles;
    for (int p = 0; p < players; p++) {
        side[p].Load(p, Hash(seed * 4 + p), kFrames);
        consoles.push_back(&side[p]);
    }
    Play(consoles, seed, kFrames, [&](Console& c, const std::vector<LinkStream*>& streams) {
        auto link = std::make_unique<LinkRollbackCable>(c.player, players, streams);
        static_cast<Side&>(c).cable = link.get();
        return link;
    });
    if (HasFatalFailure())
        return;

    EXPECT_GT(side[0].state().transfers, (uint32_t)kFrames * 5 / 6);
    for (Side& s : side) {
        EXPECT_GT(s.link->stats().rollbacks, kFrames / 30);
        EXPECT_EQ(side[0].state().transfers, s.state().transfers);
        EXPECT_EQ(side[0].state().history, s.state().history);
    }
}

// The players, and a seed.
class LinkRollbackNormalTest : public ::testing::TestWithParam<std::tuple<int, uint32_t>> {};

TEST_P(LinkRollbackNormalTest, NormalModeWordsArrive)
{
    const int players = std::get<0>(GetParam());
    const int kFrames = Frames(300);
    const uint32_t seed = std::get<1>(GetParam());
    std::vector<Side> side(players);
    std::vector<Console*> consoles;
    for (int p = 0; p < players; p++) {
        side[p].Load(p, Hash(seed * 4 + p), kFrames);
        side[p].with_normal = true;
        side[p].normal().count = 0;
        consoles.push_back(&side[p]);
    }
    Play(consoles, seed, kFrames, [&](Console& c, const std::vector<LinkStream*>& streams) {
        auto link = std::make_unique<LinkRollbackCable>(c.player, players, streams);
        static_cast<Side&>(c).cable = link.get();
        return link;
    });
    if (HasFatalFailure())
        return;

    const NormalWords& sent = side[0].normal();
    EXPECT_GT(sent.count, (uint32_t)kFrames / 5);
    for (int p = 0; p < players; p++) {
        EXPECT_EQ(side[0].state().transfers, side[p].state().transfers);
        EXPECT_EQ(side[0].state().history, side[p].state().history);
        // Each player gets a word from the one before it on the cable, a transfer
        // later than that one.
        ASSERT_EQ(sent.count, side[p].normal().count);
        for (uint32_t i = 0; i < sent.count; i++) {
            const uint32_t late = p ? (uint32_t)p - 1 : 0;
            EXPECT_EQ(side[p].normal().word[i], i < late ? 0 : sent.word[i - late]) << "player " << p << ", " << i;
        }
    }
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

// The Game Boy's cable: the players take turns to clock, a few dozen frames
// each. The listening one's bytes, and when the clocking one starts its next
// transfer, depend on the bytes so far.
struct GBSide : Console {
    LinkRollbackGB* cable = nullptr;
    struct State {
        uint32_t steps, wait;
        uint32_t busy;  // steps left of its transfer
        uint32_t armed;
        uint32_t byte;
        uint32_t transfers, history;
    };
    static constexpr int kHalfCycles = 128, kTransferSteps = 16, kTurnFrames = 24;

    State& state() { return *reinterpret_cast<State*>(gba->g_workRAM); }

    void Exchanged(uint8_t mine, uint8_t theirs)
    {
        State& g = state();
        g.transfers++;
        g.history = Hash(g.history ^ (player ? theirs << 8 | mine : mine << 8 | theirs));
    }
    uint8_t NextByte()
    {
        const State& g = state();
        // (Often, and the sides would wait for each other most of the time.)
        const uint32_t buttons = Hash(seed + g.steps / kFrameSteps);
        return buttons % 16 ? (uint8_t)(g.transfers % 3) : (uint8_t)(g.history + buttons);
    }

    void RunFrame() override
    {
        for (int i = 0; i < kFrameSteps; i++) {
            State& g = state();
            const uint32_t frame = g.steps / kFrameSteps;
            const bool clocks = frame / kTurnFrames % 2 == (uint32_t)player;
            const bool rests = frame % kTurnFrames >= (uint32_t)kTurnFrames - 2 || frame >= last_frame;
            g.steps++;
            uint8_t got;
            if (cable->Tick(kHalfCycles, g.armed != 0, (uint8_t)g.byte, &got)) {
                Exchanged((uint8_t)g.byte, got);
                g.armed = 0;
                g.wait = 1 + Hash(g.history) % 3;
            } else if (g.busy && --g.busy == 0) {
                if (!cable->Finish(&got)) {
                    g.busy = 1;
                } else {
                    // (0xff: it was not listening. It never sends that.)
                    if (got != 0xff)
                        Exchanged((uint8_t)g.byte, got);
                    g.wait = 8 + Hash(g.history + got) % 40;
                }
            } else if (g.wait) {
                g.wait--;
            } else if (clocks && !g.busy && !rests) {
                g.armed = 0;
                g.byte = NextByte() & 0x7f;
                cable->Start((uint8_t)g.byte, kTransferSteps * kHalfCycles);
                g.busy = kTransferSteps;
            } else if (!clocks && !g.busy && !g.armed) {
                g.armed = 1;
                g.byte = NextByte() & 0x7f;
            }
        }
    }
};

// The seed, and the delay between the two.
class LinkRollbackGBTest : public ::testing::TestWithParam<std::tuple<uint32_t, int>> {};

TEST_P(LinkRollbackGBTest, BothSidesEndWithTheSameHistory)
{
    constexpr int kFrames = Frames(480);
    const uint32_t seed = std::get<0>(GetParam());
    GBSide side[2];
    for (int p = 0; p < 2; p++)
        side[p].LoadConsole(p, Hash(seed * 4 + p), kFrames);
    Play({ &side[0], &side[1] }, seed, kFrames, [](Console& c, const std::vector<LinkStream*>& streams) {
        auto link = std::make_unique<LinkRollbackGB>(c.player, streams);
        static_cast<GBSide&>(c).cable = link.get();
        return link;
    }, std::get<1>(GetParam()));
    if (HasFatalFailure())
        return;
    EXPECT_GT(side[0].state().transfers, (uint32_t)kFrames * 2);
    EXPECT_GT(side[0].link->stats().rollbacks, kFrames / 30);
    EXPECT_GT(side[1].link->stats().rollbacks, kFrames / 30);
    EXPECT_EQ(side[0].state().transfers, side[1].state().transfers);
    EXPECT_EQ(side[0].state().history, side[1].state().history);
}

// Three or four Game Boys on a Four Player Adapter: the game answers the pings,
// the first player starts the data packets, and then each sends what mostly
// stays as it is and now and then depends on all it had from everyone.
struct GB4Side : Console {
    LinkRollbackGB4* cable = nullptr;
    struct State {
        uint32_t steps, place, packets;
        uint32_t armed, byte, data_mode, starts;
        uint32_t history, connected;
        uint8_t next[16];
    };
    static constexpr int kHalfCycles = 128;
    // The history as each frame ended, the last time it was run.
    std::vector<uint32_t> ended;

    State& state() { return *reinterpret_cast<State*>(gba->g_workRAM); }

    uint32_t HistoryAt(uint32_t steps) const { return ended.at(steps / kFrameSteps - 1); }

    void Got(uint8_t got)
    {
        State& g = state();
        if (!g.data_mode && got == 0xfe)
            g.place = 0;
        if (!g.data_mode && got == 0xcc && ++g.starts == 4) {
            g.data_mode = 1;
            g.place = 0;
            memset(g.next, 0, sizeof g.next);
            g.byte = 0;
            return;
        }
        if (g.data_mode)
            g.history = Hash(g.history ^ got ^ g.place << 8);
        else if (g.place == 3)
            g.connected = got >> 4;
        g.byte = g.next[g.place];
        if (++g.place < (g.data_mode ? 16u : 4u))
            return;
        // A packet is over: what goes with the next.
        g.place = 0;
        g.packets++;
        if (!g.data_mode) {
            const bool start = player == 0 && g.packets > 30;
            const uint8_t ping[4] = { 0x88, 0x88, 0x28, 4 };
            for (int i = 0; i < 4; i++)
                g.next[i] = start ? 0xaa : ping[i];
        } else if (g.steps < last_frame * kFrameSteps && Hash(seed + g.packets) % 12 == 0) {
            const uint32_t h = Hash(g.history + seed);
            for (int i = 0; i < 4; i++)
                g.next[i] = (uint8_t)(h >> 8 * i) & 0x7f;
        }
    }

    void RunFrame() override
    {
        for (int i = 0; i < kFrameSteps; i++) {
            State& g = state();
            if (!g.steps++) {
                g.next[0] = g.next[1] = 0x88;
                g.next[2] = 0x28;
                g.next[3] = 4;
            }
            uint8_t got;
            if (cable->Tick(kHalfCycles, g.armed != 0, (uint8_t)g.byte, &got))
                Got(got);
            g.armed = 1;
        }
        const size_t frame = state().steps / kFrameSteps;
        ended.resize(std::max(ended.size(), frame));
        ended[frame - 1] = state().history;
    }
};

class LinkRollbackGB4Test : public ::testing::TestWithParam<std::tuple<int, uint32_t, int>> {};

TEST_P(LinkRollbackGB4Test, AllSidesEndWithTheSameHistory)
{
    constexpr int kFrames = Frames(400);
    const int players = std::get<0>(GetParam());
    const uint32_t seed = std::get<1>(GetParam());
    std::vector<GB4Side> side(players);
    std::vector<Console*> consoles;
    for (int p = 0; p < players; p++) {
        side[p].LoadConsole(p, Hash(seed * 4 + p), kFrames);
        consoles.push_back(&side[p]);
    }
    Play(consoles, seed, kFrames, [&](Console& c, const std::vector<LinkStream*>& streams) {
        auto link = std::make_unique<LinkRollbackGB4>(c.player, players, streams);
        static_cast<GB4Side&>(c).cable = link.get();
        return link;
    }, std::get<2>(GetParam()));
    if (HasFatalFailure())
        return;
    // As many packets as the pace has room for: 25 ms each, at 60 frames a second.
    EXPECT_GT(side[0].state().packets, (uint32_t)kFrames * 6 / 10);
    int64_t rollbacks = 0;
    for (int p = 0; p < players; p++) {
        EXPECT_TRUE(side[p].state().data_mode);
        EXPECT_EQ(side[p].state().connected, (1u << players) - 1) << "player " << p;
        rollbacks += side[p].link->stats().rollbacks;
        EXPECT_EQ(side[p].cable->adapter().phase, GbFourPlayerAdapter::kData);
    }
    // A side that is always the last to run has all it needs by then, and
    // without a delay each may have.
    if (std::get<2>(GetParam())) {
        EXPECT_GT(rollbacks, 0);
    }
    // The same bytes for all, compared at a frame that all have run and that
    // is final (the games are quiet by then).
    uint32_t least = UINT32_MAX;
    for (GB4Side& s : side)
        least = std::min(least, s.state().steps);
    for (GB4Side& s : side)
        EXPECT_EQ(s.HistoryAt(least), side[0].HistoryAt(least));
}

// Two games that look for each other at a link club: each listens for a moment
// now and then, and one clocks a transfer, or both do. One that meets nobody
// goes on until the other game listens (kStretch in linkRollbackGB.cpp), as
// far as is known of that, which may change while it waits.
struct GBClubSide : Console {
    LinkRollbackGB* cable = nullptr;
    struct State {
        uint32_t steps, wait;
        uint32_t busy;   // steps left of its transfer
        uint32_t armed;  // steps left to listen
        uint32_t byte;
        uint32_t history;
        uint32_t met, received;
    };
    static constexpr int kHalfCycles = 128, kTransferSteps = 16;
    static constexpr uint32_t kMost = 16000;

    State& state() { return *reinterpret_cast<State*>(gba->g_workRAM); }
    // Its transfers that met the other side, and the ones it received: this
    // side's byte and the other's.
    uint16_t* met() { return reinterpret_cast<uint16_t*>(gba->g_workRAM + 1024); }
    uint16_t* received() { return met() + kMost; }

    void Next(uint32_t got)
    {
        State& g = state();
        g.history = Hash(g.history ^ got ^ g.byte << 8);
        g.wait = 1 + g.history % 200;
        const uint32_t buttons = Hash(seed + g.steps / kFrameSteps);
        g.byte = (buttons % 8 ? g.met + g.received : g.history >> 8) & 0x7f;
    }

    void RunFrame() override
    {
        for (int i = 0; i < kFrameSteps; i++) {
            State& g = state();
            g.steps++;
            uint8_t got;
            if (cable->Tick(kHalfCycles, g.armed != 0, (uint8_t)g.byte, &got)) {
                if (g.received < kMost)
                    received()[g.received++] = (uint16_t)(got << 8 | g.byte);
                g.armed = 0;
                Next(got);
            } else if (g.busy && --g.busy == 0) {
                if (!cable->Finish(&got)) {
                    g.busy = 1;
                } else {
                    if (got != 0xff && g.met < kMost)
                        met()[g.met++] = (uint16_t)(g.byte << 8 | got);
                    Next(got);
                }
            } else if (g.armed) {
                if (--g.armed == 0) {
                    Next(0x100);
                    // Not with another byte before a transfer that met it
                    // with this one is through.
                    g.wait += kTransferSteps + 2;
                }
            } else if (g.wait) {
                g.wait--;
            } else if (!g.busy && g.steps < last_frame * kFrameSteps) {
                // Player 1 clocks less often, or both would all the time.
                if (g.history % (player ? 6 : 2) == 0) {
                    cable->Start((uint8_t)g.byte, kTransferSteps * kHalfCycles);
                    g.busy = kTransferSteps;
                } else {
                    g.armed = 8 + (g.history >> 16) % 40;
                }
            }
        }
    }
};

class LinkRollbackGBClubTest : public ::testing::TestWithParam<std::tuple<uint32_t, int>> {};

TEST_P(LinkRollbackGBClubTest, BothSidesEndWithTheSameHistory)
{
    constexpr int kFrames = Frames(480);
    const uint32_t seed = std::get<0>(GetParam());
    GBClubSide side[2];
    for (int p = 0; p < 2; p++) {
        side[p].LoadConsole(p, Hash(seed * 4 + p), kFrames);
        memset(side[p].gba->g_workRAM, 0, 1024 + 4 * GBClubSide::kMost);
    }
    Play({ &side[0], &side[1] }, seed, kFrames, [](Console& c, const std::vector<LinkStream*>& streams) {
        auto link = std::make_unique<LinkRollbackGB>(c.player, streams);
        static_cast<GBClubSide&>(c).cable = link.get();
        return link;
    }, std::get<1>(GetParam()));
    if (HasFatalFailure())
        return;
    // (Player 1 clocks only now and then: a short run may have few of those.)
    EXPECT_GT(side[0].state().received + side[1].state().received, (uint32_t)kFrames / 8);
    for (int p = 0; p < 2; p++) {
        GBClubSide& from = side[p];
        GBClubSide& to = side[1 - p];
        EXPECT_GT(from.link->stats().rollbacks, kFrames / 30);
        // One that stops listening in the middle of a transfer does not get
        // it, but all it gets the other side sent, for the byte it had.
        uint32_t at = 0;
        for (uint32_t i = 0; i < to.state().received; i++, at++) {
            while (at < from.state().met && from.met()[at] != to.received()[i])
                at++;
            ASSERT_LT(at, from.state().met) << "player " << 1 - p << "'s " << i << " of " << to.state().received;
        }
    }
}

// The Wireless Adapter: each player's sends the others data now and then,
// which depends on all it had from them. Each must get all of the others',
// once and in order.
struct RfuSide : Console {
    LinkRollbackRfu* rfu = nullptr;
    struct State {
        uint32_t steps, sent, sent_hash;
        uint32_t got[4], got_hash[4];
        uint32_t room[4]; // the others' states, as last seen
        uint32_t queued;
    };
    // The adapter's, which the console's snapshot does not have.
    State adapter{};

    void RunFrame() override
    {
        for (int i = 0; i < kFrameSteps; i++) {
            State& a = adapter;
            a.steps++;
            uint32_t all = seed;
            for (int p = 0; p < 4; p++)
                all = Hash(all ^ a.got_hash[p]);
            if (!a.queued && a.steps < last_frame * kFrameSteps && Hash(all + a.steps) % 100 == 0) {
                a.queued = Hash(all) | 1;
                a.sent++;
                a.sent_hash = Hash(a.sent_hash ^ a.queued);
            }
            rfu->Update(kGrid);
        }
    }

    LinkRollbackRfu::Adapter Hooks()
    {
        LinkRollbackRfu::Adapter hooks;
        hooks.save = [this](std::vector<uint8_t>& out) {
            const auto* p = reinterpret_cast<const uint8_t*>(&adapter);
            out.insert(out.end(), p, p + sizeof adapter);
        };
        hooks.load = [this](const uint8_t* p, size_t size) {
            ASSERT_EQ(size, sizeof adapter);
            memcpy(&adapter, p, size);
        };
        hooks.collect = [this](std::vector<uint8_t>& state, std::vector<uint8_t>& data) {
            RollbackPut<uint32_t>(state, adapter.sent / 8);
            if (adapter.queued)
                RollbackPut<uint32_t>(data, adapter.queued);
            adapter.queued = 0;
        };
        hooks.take_state = [this](int from, const std::vector<uint8_t>& state) {
            const uint8_t* p = state.data();
            adapter.room[from] = RollbackGet<uint32_t>(p);
        };
        hooks.take_data = [this](int from, const uint8_t* p, size_t size) {
            ASSERT_EQ(size, 4u);
            adapter.got[from]++;
            adapter.got_hash[from] = Hash(adapter.got_hash[from] ^ RollbackGet<uint32_t>(p));
        };
        return hooks;
    }
};

class LinkRollbackRfuTest : public ::testing::TestWithParam<std::tuple<int, uint32_t, int>> {};

TEST_P(LinkRollbackRfuTest, AllGetAllOfTheOthersData)
{
    constexpr int kFrames = Frames(400);
    const int players = std::get<0>(GetParam());
    const uint32_t seed = std::get<1>(GetParam());
    std::vector<RfuSide> side(players);
    std::vector<Console*> consoles;
    for (int p = 0; p < players; p++) {
        side[p].LoadConsole(p, Hash(seed * 4 + p), kFrames);
        consoles.push_back(&side[p]);
    }
    // With a delay, what one sends is on its way that long: an entry is
    // due as late as the way takes, and all of it must still arrive.
    Play(consoles, seed, kFrames, [&](Console& c, const std::vector<LinkStream*>& streams) {
        auto& s = static_cast<RfuSide&>(c);
        auto link = std::make_unique<LinkRollbackRfu>(c.player, players, streams, s.Hooks());
        s.rfu = link.get();
        return link;
    }, std::get<2>(GetParam()));
    if (HasFatalFailure())
        return;
    for (int p = 0; p < players; p++) {
        EXPECT_GT(side[p].adapter.sent, (uint32_t)kFrames * 5 / 4);
        for (int q = 0; q < players; q++) {
            if (q == p)
                continue;
            EXPECT_EQ(side[q].adapter.got[p], side[p].adapter.sent) << "player " << p << "'s at " << q;
            EXPECT_EQ(side[q].adapter.got_hash[p], side[p].adapter.sent_hash);
            EXPECT_EQ(side[q].adapter.room[p], side[p].adapter.sent / 8);
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackGBTest,
    ::testing::Combine(::testing::Range(1u, 9u), ::testing::Values(0, 2)));
INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackGB4Test,
    ::testing::Combine(::testing::Values(3, 4), ::testing::Range(1u, 5u), ::testing::Values(0, 5)));
INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackGBClubTest,
    ::testing::Combine(::testing::Range(1u, 9u), ::testing::Values(0, 2, 10)));
INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackRfuTest,
    ::testing::Combine(::testing::Values(2, 3, 4), ::testing::Range(1u, 5u), ::testing::Values(0, 5)));
INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackNormalTest,
    ::testing::Combine(::testing::Values(2, 3, 4), ::testing::Range(1u, 5u)));
INSTANTIATE_TEST_SUITE_P(Seeds, LinkRollbackTest,
    ::testing::Combine(::testing::Values(2, 3, 4), ::testing::Range(1u, 9u)));

}  // namespace
