#include "core/gba/internal/linkRollback.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <SFML/System/Sleep.hpp>

#include "core/base/system.h"
#include "core/gba/internal/gbaLinkStream.h"

int RollbackTraceLevel()
{
    static const int level = getenv("VBAM_ROLLBACK_TRACE") ? atoi(getenv("VBAM_ROLLBACK_TRACE")) : 0;
    return level;
}

namespace {

constexpr int64_t kFrameTicks = kRollbackFrameTicks;
constexpr double kTicksPerMs = 16777.216;
// Frames of snapshots kept: more than the longest window, the frame being
// run and the frames run to catch up on top of it (over a 400 ms round trip
// a side went back 62).
constexpr size_t kHistoryFrames = 72;
constexpr int kMinWindow = 10, kMaxWindow = 56;
// Waiting on the other side, a frame call gives up after this long and runs
// no frame, so that the frontend stays responsive.
constexpr int kWaitMs = 17;
// A side that has said nothing for this long has stopped (paused, a dialog,
// a window being moved) or is gone.
constexpr uint32_t kQuietMs = 1000;
// It is told where this side is only this often, so that what it has not
// read never fills its connection however long it is stopped: a full one
// counts as gone (LinkStream::GiveUpAfter()).
constexpr uint32_t kQuietSendMs = 5000;
// The player is told that often that the game waits for it.
constexpr uint32_t kHeldUpTellMs = 2500;
// And its system has this long to answer for it, or it is gone.
constexpr int kGoneSeconds = 15;
// How far behind the other side (estimated, in frames) a side runs a frame
// more to catch up: past the estimate's own error, which is about a frame.
constexpr double kCatchUpFrames = 1.5;
// How far the trailing side trails the leading one beyond the way from it, in frames:
// the estimate's error again, so that what it does is seldom late.
constexpr double kLagFrames = 1.5;
constexpr double kFrameMs = 1000.0 / 59.7275;
// A host that waits this long on average (ms) between frame calls, or in
// its sound driver, paces them.
constexpr double kPacedIdleMs = 5.0;

// The messages every link has; the types are the link's own but for these.
enum : uint8_t {
    // i64 now, i64 final, u32 wall, u32 echo, u32 held, u32 beyond
    kMsgHorizon = 'H',
    kMsgGoodbye = 'G',
};
constexpr size_t kHorizonSize = 1 + 8 + 8 + 4 + 4 + 4 + 4;

}  // namespace

LinkRollback::LinkRollback(int player, int players, const std::vector<LinkStream*>& streams)
    : player_(player)
    , players_(players)
{
    for (size_t i = 0; i < streams.size(); i++) {
        Peer peer;
        peer.player = player == 0 ? (int)i + 1 : 0;
        peer.stream = streams[i];
        peer.stream->GiveUpAfter(kGoneSeconds);
        peers_.push_back(peer);
    }
}

LinkRollback::~LinkRollback() = default;

int64_t LinkRollback::PeersNow() const
{
    int64_t now = kRollbackNever;
    for (const Peer& p : peers_)
        now = std::min(now, p.now);
    return now;
}

double LinkRollback::RttMs() const
{
    double rtt = 0;
    for (size_t i = 0; i < peers_.size(); i++) {
        rtt = std::max(rtt, peers_[i].rtt_ms + peers_[i].beyond_ms);
        // Two of the server's clients are linked through it.
        for (size_t j = 0; j < i; j++)
            rtt = std::max(rtt, peers_[i].rtt_ms + peers_[j].rtt_ms);
    }
    return rtt;
}

uint32_t LinkRollback::QuietMs() const
{
    uint32_t quiet = 0;
    for (const Peer& p : peers_)
        quiet = std::max(quiet, WallMs() - p.wall_rx);
    return quiet;
}

int64_t LinkRollback::OldestTime() const
{
    if (!history_ || frames_.empty())
        return kRollbackNever;
    auto it = frames_.find(history_->oldest());
    return it != frames_.end() ? it->second.first : kRollbackNever;
}

void LinkRollback::Post(const std::vector<uint8_t>& msg, int except)
{
    for (size_t i = 0; i < peers_.size(); i++)
        if ((int)i != except)
            PostTo((int)i, msg);
}

void LinkRollback::PostTo(int peer, const std::vector<uint8_t>& msg)
{
    std::vector<uint8_t>& out = peers_[peer].out;
    out.insert(out.end(), msg.begin(), msg.end());
}

bool LinkRollback::TakeHeldUp()
{
    if (!held_up_ || (held_up_told_ && WallMs() - held_up_told_ < kHeldUpTellMs))
        return false;
    held_up_told_ = WallMs();
    return true;
}

void LinkRollback::SendHorizon()
{
    unanswered_ = false;
    const uint32_t wall = WallMs();
    for (size_t i = 0; i < peers_.size(); i++) {
        const Peer& p = peers_[i];
        double beyond = 0;
        for (size_t j = 0; j < peers_.size(); j++)
            if (j != i)
                beyond = std::max(beyond, peers_[j].rtt_ms);
        std::vector<uint8_t> msg{ kMsgHorizon };
        RollbackPut<int64_t>(msg, Now());
        RollbackPut<int64_t>(msg, Confirmed());
        RollbackPut<uint32_t>(msg, wall);
        RollbackPut<uint32_t>(msg, p.wall);
        RollbackPut<uint32_t>(msg, p.wall ? wall - p.wall_rx : 0);
        RollbackPut<uint32_t>(msg, (uint32_t)beyond);
        PostTo((int)i, msg);
    }
    SendStatus();
}

bool LinkRollback::HandleHorizon(int peer, const uint8_t* msg)
{
    Peer& p = peers_[peer];
    msg++;
    p.now = RollbackGet<int64_t>(msg);
    p.final = RollbackGet<int64_t>(msg);
    p.wall = RollbackGet<uint32_t>(msg);
    const uint32_t echo = RollbackGet<uint32_t>(msg);
    const uint32_t held = RollbackGet<uint32_t>(msg);
    p.beyond_ms = std::min<uint32_t>(RollbackGet<uint32_t>(msg), 10000);
    const uint32_t wall = WallMs();
    // What was sent before or during a stop of either side waited to be
    // read until its end, which is no round trip: only what this side has
    // sent since tells one. (Taken for one, each of the messages a pause of
    // 5 seconds had held up put more than half a second on the estimate,
    // and the window and the frames run to catch up went by that.)
    if (wall - p.wall_rx >= kQuietMs)
        p.stop_ended = wall;
    p.wall_rx = wall;
    if (echo && (int32_t)(echo - p.stop_ended) >= 0) {
        const double rtt = (double)(int32_t)(wall - echo - held);
        if (rtt >= 0 && rtt < 10000)
            p.rtt_ms = p.rtt_ms > 0 ? p.rtt_ms * 0.875 + rtt * 0.125 : rtt;
    }
    return true;
}

bool LinkRollback::Flush()
{
    bool ok = true;
    for (Peer& p : peers_) {
        if (p.out.empty())
            continue;
        ok = p.stream->Send(p.out.data(), p.out.size()) && ok;
        p.out.clear();
    }
    if (!ok)
        return End("The other player disconnected.");
    return !ended_;
}

bool LinkRollback::End(const char* why)
{
    if (!ended_) {
        ended_ = true;
        why_ = why;
    }
    return false;
}

void LinkRollback::Goodbye()
{
    if (ended_)
        return;
    Post({ kMsgGoodbye });
    Flush();
    ended_ = true;
}

void LinkRollback::GoBack(int64_t when, const char* why)
{
    if (when < back_to_) {
        back_to_ = when;
        back_why_ = why;
    }
}

bool LinkRollback::Receive()
{
    for (size_t i = 0; i < peers_.size(); i++) {
        LinkStream& stream = *peers_[i].stream;
        if (!stream.Pump())
            return End("The other player disconnected.");
        while (stream.Buffered() > 0) {
            const uint8_t* const msg = stream.Data();
            const size_t have = stream.Buffered();
            int size;
            if (msg[0] == kMsgHorizon)
                size = (int)kHorizonSize;
            else if (msg[0] == kMsgGoodbye)
                return End("The other player closed the link.");
            else
                size = MessageSize(msg, have);
            if (size < 0) {
                // No message: passed over, to where one begins.
                RB_TRACE("P%d unknown message %02x (%zu bytes in)\n", player_, msg[0], have);
                stream.Consume(1);
                continue;
            }
            if (size == 0 || have < (size_t)size)
                break;
            if (!(msg[0] == kMsgHorizon ? HandleHorizon((int)i, msg) : Handle((int)i, msg, (size_t)size)))
                return false;
            stream.Consume((size_t)size);
            unanswered_ = true;
        }
    }
    Received();
    return !ended_;
}

bool LinkRollback::WaitAny(int ms)
{
    // A stream at a time, but all have been looked at within the time.
    const int each = std::max(1, ms / (int)peers_.size());
    for (Peer& p : peers_) {
        const LinkStream::Result r = p.stream->Fill(p.stream->Buffered() + 1, each);
        if (r == LinkStream::Result::Dropped || r == LinkStream::Result::Suspended)
            return false;
        if (r == LinkStream::Result::Ok)
            return true;
    }
    return true;
}

int64_t LinkRollback::FinalFrames() const
{
    // A frame is final once the next one starts in the confirmed history
    // (the newest frame's end is not known before it is run), before its
    // end: what may still change at that time is in the frame before.
    const int64_t confirmed = Confirmed();
    for (auto it = frames_.rbegin(); it != frames_.rend(); ++it) {
        if (it->second.first < confirmed)
            return it->first; // frames before this one end by its start
    }
    return frames_.empty() ? 0 : frames_.begin()->first;
}

void LinkRollback::TraceWait() const
{
    const int64_t final = Confirmed();
    fprintf(stderr, "wait P%d: frame %lld lag %.1f window %d rtt %.0f", player_, (long long)frame_,
        (double)(Now() - final) / kFrameTicks, Window(), RttMs());
    for (const Peer& p : peers_)
        fprintf(stderr, " | P%d now %+.1f final %+.1f", p.player, (double)(p.now - Now()) / kFrameTicks,
            (double)(p.final - Now()) / kFrameTicks);
    DescribeWait();
    fprintf(stderr, "\n");
}

int LinkRollback::Window() const
{
    // The final history trails by about a round trip and a half (the
    // slave's by the master's round trip and the way to it), and by a
    // round trip more for each turn of an exchange nothing could guess
    // (one game's block answering the other's request): the window takes
    // a few of those, which the history makes up for once the games idle.
    // Longer is not better: a side that goes back runs every frame up to
    // its present again before the other side has its answers to all of
    // them, and each turn takes that much longer.
    const int frames = (int)std::ceil((RttMs() * 4 + 60) / (1000.0 / 60));
    return std::max(kMinWindow, std::min(kMaxWindow, frames));
}

bool LinkRollback::Rollback(const RunFrameFn& run_frame)
{
    const int64_t when = back_to_;
    back_to_ = kRollbackNever;
    // The newest frame that starts before it. Not one that starts at that
    // very time: the frame before it ran up to then, so what happened then
    // is in this one's snapshot already. Gone back to, it kept the transfer
    // that was to be run again as it had been: the two sides' histories
    // then differed for good, and each waited for the other without end
    // (one frame in about a thousand starts on a line of the grid).
    int64_t frame = -1;
    for (auto it = frames_.rbegin(); it != frames_.rend(); ++it) {
        if (it->second.first < when) {
            frame = it->first;
            break;
        }
    }
    if (frame < 0 || frame < history_->oldest()) {
        fprintf(stderr,
            "rollback P%d: out of step: back to %lld (frame %lld), history from frame %lld, at frame "
            "%lld now %lld, final %lld, peers now %lld, window %d (%s)\n",
            player_, (long long)when, (long long)frame, (long long)history_->oldest(),
            (long long)frame_, (long long)Now(), (long long)Confirmed(), (long long)PeersNow(),
            Window(), back_why_);
        return End("The link fell out of step with the other player.");
    }

    const int64_t from = frames_[frame].first;
    BeginReplay(from);
    replaying_ = true;
    const bool ok = history_->Rollback(frame, [&](int64_t f) {
        auto& entry = frames_[f];
        entry.first = Now();
        run_frame(entry.second);
        if (frame_hook_)
            frame_hook_(f);
        // What this frame has for the other side goes now: it is waiting
        // for it, and the frames still to run again take a while.
        ReplayedFrame();
        Flush();
    });
    replaying_ = false;
    if (!ok)
        return End("The link fell out of step with the other player.");

    const int64_t depth = frame_ - frame;
    RB_TRACE("P%d back to frame %lld for %lld (%lld frames): %s\n", player_, (long long)frame,
        (long long)when, (long long)depth, back_why_);
    stats_.rollbacks++;
    stats_.frames_replayed += depth;
    stats_.max_depth = std::max<int64_t>(stats_.max_depth, depth);

    FinishReplay(from);
    return Flush();
}

bool LinkRollback::Frame(Emulator& emu, int ticks, const RunFrameFn& run_frame)
{
    const uint32_t called = WallMs();
    if (returned_ms_)
        idle_ms_ += (std::min((double)(called - returned_ms_) + sound_ms_, 100.0) - idle_ms_) * 0.05;
    const double sound = emu.emuSoundWaitMs;
    const bool ok = FrameBody(emu, ticks, run_frame);
    sound_ms_ = emu.emuSoundWaitMs - sound;
    returned_ms_ = WallMs();
    return ok;
}

void LinkRollback::Idle(Emulator& emu, int ms, const RunFrameFn& run_frame)
{
    (void)emu;
    sf::Clock spent;
    for (;;) {
        const int left = ms - spent.getElapsedTime().asMilliseconds();
        if (left <= 0)
            return;
        if (ended_ || !history_) {
            sf::sleep(sf::milliseconds(left));
            return;
        }
        if (!WaitAny(peers_.size() > 1 ? std::min(left, 2 * (int)peers_.size()) : left)) {
            // The next frame call ends the session.
            sf::sleep(sf::milliseconds(std::max<int>(0, ms - spent.getElapsedTime().asMilliseconds())));
            return;
        }
        if (!Receive())
            return;
        if (back_to_ != kRollbackNever && !Rollback(run_frame))
            return;
        LearnFinal();
        learned_to_ = std::max(learned_to_, Confirmed());
    }
}

// Whether this side is so far behind that it is to run a frame more.
bool LinkRollback::CatchUpDue()
{
    if (idle_ms_ < kPacedIdleMs)
        return false;
    // The trailing side is to trail the leading one by the way there and a
    // little: what the leading one does then reaches it before its game is
    // at that time, and it runs it as it comes. Level with the master the
    // GBA cable's slave ran every transfer's time before the transfer came,
    // and went back for each (three frames run again for every frame at
    // 40 ms one way, eight at 150). The leading side guesses what the other
    // does that much further ahead instead, and goes back that much further
    // for a wrong guess, but only for those. Neither player's buttons wait:
    // each game takes its own at its own time. Not where the window is at
    // its longest already (a round trip past 220 ms): the leading side's
    // final history is that much older too, and it would wait more (a tenth
    // to a third more, measured at 300 to 400 ms).
    const double room = std::max(0.0, std::min(1.0, (kMaxWindow - Window()) / 8.0));
    bool known = false;
    double ahead = 0;
    for (const Peer& p : peers_) {
        if (!p.wall_rx || p.rtt_ms <= 0)
            continue;
        // The other side's time as it last said, plus the way here: not run
        // on by the clock since, which would take it for running at the
        // console's rate (two unthrottled sides are not).
        const double peer = (double)p.now + p.rtt_ms / 2 * kTicksPerMs;
        const double lag = (p.rtt_ms / 2 / kFrameMs + kLagFrames) * room;
        const double a = ((double)Now() - peer) / kFrameTicks - lag * Lead();
        ahead = known ? std::min(ahead, a) : a;
        known = true;
    }
    if (!known)
        return false;
    stats_.ahead = ahead;
    if (ahead >= -kCatchUpFrames || frame_ < next_skip_)
        return false;
    // Far behind, faster.
    next_skip_ = frame_ + (ahead < -4 * kCatchUpFrames ? 2 : 8);
    return true;
}

bool LinkRollback::FrameBody(Emulator& emu, int ticks, const RunFrameFn& run_frame)
{
    if (ended_)
        return false;
    if (RollbackTraceLevel() == 3 && WallMs() - status_at_ >= 2000) {
        status_at_ = WallMs();
        fprintf(stderr,
            "rollback P%d: frame %lld now %lld final %lld | peers now %lld | "
            "waits %lld caught up %lld back %lld (%lld again) | rtt %.0f window %d ahead %.1f\n",
            player_, (long long)frame_, (long long)Now(), (long long)Confirmed(),
            (long long)PeersNow(), (long long)stats_.waits, (long long)stats_.catch_ups,
            (long long)stats_.rollbacks, (long long)stats_.frames_replayed, RttMs(), Window(), stats_.ahead);
    }
    if (!history_) {
        history_ = std::make_unique<RollbackHistory>(emu, kHistoryFrames,
            [this](std::vector<uint8_t>& out) { SaveState(out); },
            [this](const std::vector<uint8_t>& in) { LoadState(in); });
    }

    if (!Receive())
        return false;
    if (back_to_ != kRollbackNever && !Rollback(run_frame))
        return false;

    LearnFinal();
    learned_to_ = std::max(learned_to_, Confirmed());

    // Too far past the final history, or past the other side: wait for it.
    // The master's history is final while the games make no transfers,
    // however far behind the slave is, and a master that ran on past a
    // paused slave stood still at the next transfer until the slave had
    // run all that time (two thirds of the pause).
    sf::Clock waited;
    bool waiting = false;
    while (Now() - std::min(Confirmed(), PeersNow()) > (int64_t)Window() * kFrameTicks) {
        if (!waiting) {
            waiting = true;
            stats_.waits++;
            if (RollbackTraceLevel() == 3 || RollbackTraceLevel() == 1)
                TraceWait();
            held_up_ = QuietMs() >= kQuietMs;
            // What came in is answered however long ago that was: it may
            // have taken this side as long to run its frames again, and the
            // other side has not stopped but waits for the answer. (Two slow
            // computers each took the other for stopped so, and stood still
            // for 5 seconds.)
            if (!held_up_ || unanswered_ || WallMs() - quiet_sent_ >= kQuietSendMs) {
                quiet_sent_ = WallMs();
                SendHorizon();
                if (!Flush())
                    return false;
            }
        }
        stats_.unconfirmed = (double)(Now() - Confirmed()) / kFrameTicks;
        stats_.final_frames = FinalFrames();
        const int ms = waited.getElapsedTime().asMilliseconds();
        if (ms >= kWaitMs) {
            stats_.wait_ms += ms;
            return true;
        }
        if (!WaitAny(2))
            return End("The other player disconnected.");
        if (!Receive())
            return false;
        if (back_to_ != kRollbackNever && !Rollback(run_frame))
            return false;
    }
    if (waiting)
        stats_.wait_ms += waited.getElapsedTime().asMilliseconds();
    held_up_ = false;
    held_up_told_ = 0;

    // Keep the clocks together: a side well behind the other, latency
    // allowed for, runs a frame more now and then, silently (as a frame
    // skip), or the other keeps waiting for it. The side ahead cannot let
    // a frame go instead: a frontend's pacing, by the clock or by the
    // sound, makes up for a frame that took no time.
    // Only a side its host paces has the time for a frame more: one run as
    // fast as it goes (the tests, a fast-forward) would only fall further
    // behind doing it. The host's pacing is the time it takes between a
    // frame call's return and the next call (the calls' own spacing
    // counts this side's waits too), and the time the sound driver holds
    // the frame up, which is all of it in the wx and Qt ports: not counted,
    // two players' computers whose clocks differ drifted apart there until
    // the one ahead waited for every frame.
    const bool catch_up = CatchUpDue();
    if (!CheckReplay(emu, run_frame))
        return false;
    if (catch_up) {
        stats_.catch_ups++;
        if (!RunFrame(emu, ticks, true, run_frame))
            return false;
    }
    return RunFrame(emu, ticks, false, run_frame);
}

// VBAM_ROLLBACK_CHECK=K: every K frames, where nothing waits to be
// corrected, goes back K frames and runs them again, and ends the link
// unless the game is then exactly where it was. Whatever a frame run again
// does not find as it was the first time (state a snapshot leaves out, a
// read that is not recorded) shows here, at the frame it happens in.
bool LinkRollback::CheckReplay(Emulator& emu, const RunFrameFn& run_frame)
{
    static const int every = getenv("VBAM_ROLLBACK_CHECK") ? atoi(getenv("VBAM_ROLLBACK_CHECK")) : 0;
    // Not the first frames: a frontend still sets its game up in them.
    if (every <= 0 || frame_ < 120 || frame_ % every || frame_ - history_->oldest() <= every || back_to_ != kRollbackNever)
        return true;
    const int64_t from = frames_[frame_ - every].first;
    // Only with all that happened on the link in those frames known and
    // used as it was: another would rightly give another state.
    if (!Settled(from))
        return true;
    std::vector<uint8_t> before, after;
    if (!emu.emuSnapshot(before))
        return true;
    std::vector<uint8_t> link_before, link_after;
    SaveState(link_before);
    const int64_t now = Now();
    GoBack(from + 1, "the check"); // to the frame that starts then
    if (!Rollback(run_frame))
        return false;
    if (!emu.emuSnapshot(after))
        return true;
    size_t first = 0, differ = before.size() != after.size() ? 1 : 0;
    for (size_t i = 0; i < before.size() && i < after.size(); i++) {
        if (before[i] != after[i] && !differ++)
            first = i;
    }
    SaveState(link_after);
    if (!differ && link_before == link_after)
        return true;
    fprintf(stderr,
        "rollback P%d: frame %lld, the %d frames before it run again: %zu bytes of the state differ, the first "
        "at %zu of %zu; the link at %lld was at %lld\n",
        player_, (long long)frame_, every, differ, first, before.size(), (long long)Now(),
        (long long)now);
    return End("A frame run again did not come out as it had.");
}

bool LinkRollback::RunFrame(Emulator& emu, int ticks, bool silent, const RunFrameFn& run_frame)
{
    frames_[frame_] = { Now(), ticks };
    if (!history_->BeginFrame(frame_))
        return End("The link cannot keep this game's state.");
    emu.emuSilent = silent;
    run_frame(ticks);
    emu.emuSilent = false;
    if (frame_hook_)
        frame_hook_(frame_);
    frame_++;
    stats_.frames++;
    stats_.rtt_ms = RttMs();
    stats_.window = Window();
    stats_.unconfirmed = (double)(Now() - Confirmed()) / kFrameTicks;
    stats_.final_frames = FinalFrames();

    SendHorizon();
    if (!Flush())
        return false;
    const int64_t oldest = history_->oldest();
    while (!frames_.empty() && frames_.begin()->first < oldest)
        frames_.erase(frames_.begin());
    if (!frames_.empty())
        Prune(frames_.begin()->second.first);
    return true;
}
