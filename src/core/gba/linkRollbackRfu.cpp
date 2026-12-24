#include "core/gba/internal/linkRollbackRfu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr double kFrameMs = 1000.0 / 59.7275;
// The delay beyond the way there: a side reads what has come once a frame
// and the clocks are together to within a frame or so.
constexpr double kSpareFrames = 2.5;
constexpr int kMinDelay = 2;
// The longest, in frames: past that a game's own patience is at stake.
constexpr int kMaxDelay = 12;
constexpr int kFirstDelay = 4;
// It gets shorter only once it has been longer than it need be for so long.
constexpr uint32_t kShorterAfterMs = 10000;

// VBAM_ROLLBACK_RFU_DELAY=N: always N frames (to try games with).
int FixedDelay()
{
    static const int frames
        = getenv("VBAM_ROLLBACK_RFU_DELAY") ? atoi(getenv("VBAM_ROLLBACK_RFU_DELAY")) : -1;
    return frames;
}

}  // namespace

// An entry: i64 when it is due, u16 the state's size, the state, the data.

LinkRollbackRfu::LinkRollbackRfu(int player, int players, const std::vector<LinkStream*>& streams, Adapter adapter)
    : LinkRollbackLog(player, players, streams)
    , adapter_(std::move(adapter))
{
    delays_[0] = (FixedDelay() >= 0 ? FixedDelay() : kFirstDelay) * kRollbackFrameTicks;
}

int64_t LinkRollbackRfu::Delay(int64_t when) const
{
    auto it = delays_.upper_bound(when);
    return it == delays_.begin() ? it->second : std::prev(it)->second;
}

bool LinkRollbackRfu::Update(int ticks)
{
    now_ += ticks;
    bool any = false;
    while (now_ >= next_) {
        Exchange();
        next_ += kExchange;
        any = true;
    }
    return any;
}

void LinkRollbackRfu::Exchange()
{
    std::vector<uint8_t> state, data;
    adapter_.collect(state, data);
    if (state != told_ || !data.empty()) {
        // In turn: never due before the one before it.
        due_ = std::max(due_, next_ + Delay(next_));
        Entry entry;
        RollbackPut<int64_t>(entry, due_);
        RollbackPut<uint16_t>(entry, (uint16_t)state.size());
        entry.insert(entry.end(), state.begin(), state.end());
        entry.insert(entry.end(), data.begin(), data.end());
        if (entry.size() <= kMaxEntry) {
            Tell(next_, entry);
            told_ = state;
            stats_.transfers += replaying() ? 0 : 1;
        }
    }
    for (int p = 0; p < players_; p++) {
        if (p == player_)
            continue;
        Other& other = others_[p];
        const Log& theirs = log(p);
        for (auto it = theirs.upper_bound(other.taken); it != theirs.end(); ++it) {
            const Entry& entry = it->second;
            const uint8_t* at = entry.data();
            const uint8_t* const end = at + entry.size();
            if (entry.size() < 10) {
                other.taken = it->first;
                continue;
            }
            const int64_t due = RollbackGet<int64_t>(at);
            if (due > next_)
                break;
            const size_t size = std::min<size_t>(RollbackGet<uint16_t>(at), (size_t)(end - at));
            other.taken = it->first;
            other.state.assign(at, at + size);
            at += size;
            if (at < end)
                adapter_.take_data(p, at, (size_t)(end - at));
        }
        if (!other.state.empty())
            adapter_.take_state(p, other.state);
    }
}

void LinkRollbackRfu::Changed(int player, int64_t when, const Entry* before, const Entry* after)
{
    (void)player;
    (void)when;
    for (const Entry* entry : { before, after }) {
        if (!entry || entry->size() < 10)
            continue;
        const uint8_t* at = entry->data();
        const int64_t due = RollbackGet<int64_t>(at);
        if (due > now_)
            continue;
        if (after)
            stats_.wrong_guesses++;
        GoBack(due, "late data");
    }
}

void LinkRollbackRfu::Received()
{
    const double rtt = RttMs();
    if (FixedDelay() >= 0 || rtt <= 0)
        return;
    const int frames = std::max(kMinDelay,
        std::min(kMaxDelay, (int)std::ceil(rtt / 2 / kFrameMs + kSpareFrames)));
    const int64_t want = frames * kRollbackFrameTicks;
    const int64_t have = delays_.rbegin()->second;
    if (want >= have) {
        settled_ms_ = WallMs();
    } else if (want > have - 2 * kRollbackFrameTicks || WallMs() - settled_ms_ < kShorterAfterMs) {
        return;
    }
    if (want == have)
        return;
    settled_ms_ = WallMs();
    // From the present on, which no frame has run yet.
    delays_[now_ + 1] = want;
    RB_TRACE("P%d delay %d frames from %lld (rtt %.0f)\n", player_, frames, (long long)now_, rtt);
}

void LinkRollbackRfu::SaveState(std::vector<uint8_t>& out) const
{
    out.clear();
    RollbackPut<int64_t>(out, now_);
    RollbackPut<int64_t>(out, next_);
    RollbackPut<int64_t>(out, due_);
    auto put = [&out](const std::vector<uint8_t>& bytes) {
        RollbackPut<uint16_t>(out, (uint16_t)bytes.size());
        out.insert(out.end(), bytes.begin(), bytes.end());
    };
    put(told_);
    for (const Other& other : others_) {
        RollbackPut<int64_t>(out, other.taken);
        put(other.state);
    }
    adapter_.save(out);
}

void LinkRollbackRfu::LoadState(const std::vector<uint8_t>& in)
{
    const uint8_t* at = in.data();
    now_ = RollbackGet<int64_t>(at);
    next_ = RollbackGet<int64_t>(at);
    due_ = RollbackGet<int64_t>(at);
    auto get = [&at](std::vector<uint8_t>& bytes) {
        const size_t size = RollbackGet<uint16_t>(at);
        bytes.assign(at, at + size);
        at += size;
    };
    get(told_);
    for (Other& other : others_) {
        other.taken = RollbackGet<int64_t>(at);
        get(other.state);
    }
    adapter_.load(at, (size_t)(in.data() + in.size() - at));
}

bool LinkRollbackRfu::Settled(int64_t from) const
{
    (void)from; // what is in the logs was used as it is
    return true;
}

void LinkRollbackRfu::DescribeWait() const
{
    fprintf(stderr, " | delay %.0f frames", (double)delays_.rbegin()->second / kRollbackFrameTicks);
    LinkRollbackLog::DescribeWait();
}
