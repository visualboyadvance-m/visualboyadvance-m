#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_

// The rollback link (doc/link-rollback.md): each game runs on its own
// machine without waiting for the others, on a guess of what they do on the
// link, and goes back and runs its frames again when the truth comes in.
//
// This is what the links have in common: the connections, the frames and
// their snapshots, going back, waiting for a side that is too far behind
// and keeping the clocks together. What the sides tell each other, what is
// guessed and how far the history is final are each link's own:
// linkRollbackCable.h (the GBA's cable), linkRollbackLog.h (the Game Boy's
// cable and the Wireless Adapter).

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include <SFML/System/Clock.hpp>
#include <SFML/System/Time.hpp>

#include "core/base/rollback.h"
#include "core/gba/gbaLink.h"

class Emulator;
class LinkStream;

// The session's time is in the GBA's cycles (16.78 MHz), whatever the game.
inline constexpr int64_t kRollbackFrameTicks = 280896;
inline constexpr int64_t kRollbackNever = INT64_MAX;

// VBAM_ROLLBACK_TRACE=1: what the rollback link does, to stderr; 2: only
// what became final, which must be the same on all sides; 3: a status now
// and then, and why it waits; 4: each wrong guess.
int RollbackTraceLevel();
#define RB_TRACE(...)                                  \
    do {                                               \
        if (RollbackTraceLevel() == 1)                 \
            fprintf(stderr, "rollback: " __VA_ARGS__); \
    } while (0)

// Little-endian fields of the messages.
template <typename T>
void RollbackPut(std::vector<uint8_t>& v, T x)
{
    for (size_t i = 0; i < sizeof(T); i++)
        v.push_back((uint8_t)((uint64_t)x >> (8 * i)));
}
template <typename T>
T RollbackGet(const uint8_t*& p)
{
    uint64_t x = 0;
    for (size_t i = 0; i < sizeof(T); i++)
        x |= (uint64_t)p[i] << (8 * i);
    p += sizeof(T);
    return (T)x;
}

class LinkRollback {
public:
    using RunFrameFn = std::function<void(int)>;

    virtual ~LinkRollback();

    // Between two frames: takes in what the other sides sent, runs frames
    // again if it showed a guess wrong, and runs the next frame with
    // run_frame, or waits up to a frame's time for the others and runs
    // none. false, having run none, once the session is over (why()).
    bool Frame(Emulator& emu, int ticks, const RunFrameFn& run_frame);

    // Between two frames, with `ms` milliseconds to spare: takes in what
    // the other sides send as it comes and runs frames again for it.
    void Idle(Emulator& emu, int ms, const RunFrameFn& run_frame);

    // Held up by another side, which has said nothing for a while: true
    // whenever it is time to say so (again: the frontends take a message
    // down after 3 seconds, and the game goes on standing still).
    bool TakeHeldUp();

    // Tells the other sides the session is over.
    void Goodbye();

    const char* why() const { return why_; }
    const LinkRollbackStats& stats() const { return stats_; }
    void set_frame_hook(LinkRollbackFrameHook hook) { frame_hook_ = hook; }

protected:
    // Each stream is a connection, in a session (LinkStream::Begin()),
    // which the protocol has to itself: a client's (player > 0) to the
    // server, the server's (player 0) to players 1, 2, 3.
    LinkRollback(int player, int players, const std::vector<LinkStream*>& streams);

    // ---- What a link has of its own ------------------------------------

    // The link's part of a frame's snapshot. LoadState() starts frames that
    // run again; what they do is in replaying() until FinishReplay().
    virtual void SaveState(std::vector<uint8_t>& out) const = 0;
    virtual void LoadState(const std::vector<uint8_t>& in) = 0;
    // The session's time, in cycles.
    virtual int64_t Now() const = 0;
    // The time up to which this side's history is final.
    virtual int64_t Confirmed() const = 0;
    // A message's size by its first bytes; 0: not all of those are in, -1:
    // no message of the link's.
    virtual int MessageSize(const uint8_t* msg, size_t have) const = 0;
    // Takes a message in; false once the session is over (End()).
    virtual bool Handle(int peer, const uint8_t* msg, size_t size) = 0;
    // What the others have said has all been taken in.
    virtual void Received() {}
    // Frames from the one that began at `from` are to run again, and have.
    virtual void BeginReplay(int64_t from) { (void)from; }
    virtual void ReplayedFrame() {}
    virtual void FinishReplay(int64_t from) { (void)from; }
    // With where this side is, more of the link's.
    virtual void SendStatus() {}
    // Learns from what has become final.
    virtual void LearnFinal() {}
    // Nothing before `from` is gone back to any more.
    virtual void Prune(int64_t from) = 0;
    // More on why it waits, for the trace.
    virtual void DescribeWait() const {}
    // Whether everything since `from` is known and was used as it is.
    virtual bool Settled(int64_t from) const = 0;
    // Whether this side's clock is to lead the others' (1), to trail them
    // (-1) or neither: what the leading side does then reaches the trailing
    // one before its game is there.
    virtual int Lead() const { return player_ == 0 ? 1 : -1; }

    // ---- For the link ---------------------------------------------------

    struct Peer {
        int player = 0;
        LinkStream* stream = nullptr;
        std::vector<uint8_t> out;
        // How far it has run and its history is final, at what time of its
        // clock it said so, and when that arrived.
        int64_t now = 0, final = 0;
        uint32_t wall = 0, wall_rx = 0;
        // When the last stop of either side ended, by this side's clock.
        uint32_t stop_ended = 0;
        double rtt_ms = 0;
        // The longest round trip from it to another side.
        double beyond_ms = 0;
    };
    std::vector<Peer>& peers() { return peers_; }
    const std::vector<Peer>& peers() const { return peers_; }
    // The least any of the sides this one is connected to has run.
    int64_t PeersNow() const;
    // The round trip to the farthest side.
    double RttMs() const;

    // Queues a message for all the peers (but one), or one.
    void Post(const std::vector<uint8_t>& msg, int except = -1);
    void PostTo(int peer, const std::vector<uint8_t>& msg);
    // Sends what is queued.
    bool Flush();
    bool End(const char* why);

    void GoBack(int64_t when, const char* why);
    bool replaying() const { return replaying_; }
    // How far the history was final when it was last learned from.
    int64_t LearnedTo() const { return learned_to_; }
    uint32_t WallMs() const { return (uint32_t)wall_clock_.getElapsedTime().asMilliseconds() + 1; }
    // The oldest frame kept starts then; kRollbackNever: none is.
    int64_t OldestTime() const;
    // A frame's number that the session's time is in.
    int64_t frame() const { return frame_; }

    const int player_;
    const int players_;
    LinkRollbackStats stats_{};

private:
    bool Receive();
    bool HandleHorizon(int peer, const uint8_t* msg);
    void SendHorizon();
    bool Rollback(const RunFrameFn& run_frame);
    // Frames this side may run past the final history.
    int Window() const;
    void TraceWait() const;
    bool FrameBody(Emulator& emu, int ticks, const RunFrameFn& run_frame);
    bool CatchUpDue();
    bool CheckReplay(Emulator& emu, const RunFrameFn& run_frame);
    // Runs the next frame (silent: one to catch up, unseen and unheard).
    bool RunFrame(Emulator& emu, int ticks, bool silent, const RunFrameFn& run_frame);
    // The frames from 0 to this (not included) that can no longer change.
    int64_t FinalFrames() const;
    // Waits for something from any peer; false: a connection is lost.
    bool WaitAny(int ms);
    // How long the quietest side has said nothing.
    uint32_t QuietMs() const;

    std::vector<Peer> peers_;
    std::unique_ptr<RollbackHistory> history_;

    // Frames: their numbers, start times and ticks, for going back.
    int64_t frame_ = 0;
    std::map<int64_t, std::pair<int64_t, int>> frames_;

    // Where to go back to before the next frame (kRollbackNever: nowhere).
    int64_t back_to_ = kRollbackNever;
    const char* back_why_ = "";
    bool replaying_ = false;

    sf::Clock wall_clock_;
    // When a held up side last said where it is.
    uint32_t quiet_sent_ = 0;
    int64_t learned_to_ = 0;
    // Something came in since the others were last told where this side is.
    bool unanswered_ = false;
    bool held_up_ = false;
    uint32_t held_up_told_ = 0; // when it was said, 0: not yet
    // When the last status line went (VBAM_ROLLBACK_TRACE=3).
    uint32_t status_at_ = 0;
    // The frame from which the clocks may let a frame go again.
    int64_t next_skip_ = 0;
    // The wall clock as the last frame call returned, how long that call
    // waited in the sound driver, and the time the host has to spare on
    // average: that and what it takes between a return and the next call.
    uint32_t returned_ms_ = 0;
    double sound_ms_ = 0;
    double idle_ms_ = 0;

    const char* why_ = "";
    bool ended_ = false;
    LinkRollbackFrameHook frame_hook_ = nullptr;
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_
