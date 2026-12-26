#include "core/gba/internal/linkRollbackGB4.h"

#include <cstdio>
#include <cstring>
#include <type_traits>

namespace {

// Half a machine cycle of a Game Boy, in the session's.
constexpr int64_t kHalfCycle = 8;

}  // namespace

LinkRollbackGB4::LinkRollbackGB4(int player, int players, const std::vector<LinkStream*>& streams)
    : LinkRollbackLog(player, players, streams)
{
    // Its bytes are compared, the padding too.
    memset(&st_, 0, sizeof(st_));
    st_.port.Reset(0);
}

void LinkRollbackGB4::Gather(int64_t end, Replies& replies) const
{
    memset(&replies, 0, sizeof(replies));
    for (int p = 0; p < players_; p++) {
        auto it = log(p).upper_bound(end);
        if (it == log(p).begin())
            continue;
        const Entry& entry = std::prev(it)->second;
        if (entry.size() < sizeof(GbFourPlayerReply))
            continue;
        memcpy(replies[p].data, entry.data(), sizeof(replies[p].data));
        replies[p].restart = entry[sizeof(replies[p].data)] != 0;
    }
}

bool LinkRollbackGB4::Tick(int half_cycles, bool listening, uint8_t byte, uint8_t* received)
{
    st_.now += half_cycles * kHalfCycle;
    GbFourPlayerPort& port = st_.port;
    if (st_.now < port.NextByte())
        return false;
    if (port.NeedsReplies()) {
        Used used;
        used.end = port.last_end;
        Gather(used.end, used.replies);
        used_[port.NextByte()] = used;
        port.TakeReplies(used.replies);
        stats_.transfers += replaying() ? 0 : 1;
        RB_TRACE("P%d packet at %lld (now %lld): phase %d, connected %x\n", player_, (long long)port.start,
            (long long)st_.now, port.adapter.phase, port.adapter.connected);
    }
    if (port.Clock(player_, listening, byte, received)) {
        Replies last;
        Gather(port.last_end, last);
        if (port.reply != last[player_]) {
            Entry entry(sizeof(port.reply.data) + 1);
            memcpy(entry.data(), port.reply.data, sizeof(port.reply.data));
            entry.back() = port.reply.restart;
            Tell(port.last_end, entry);
        }
    }
    return listening;
}

void LinkRollbackGB4::SaveState(std::vector<uint8_t>& out) const
{
    static_assert(std::is_trivially_copyable<State>::value, "copied as bytes");
    const auto* p = reinterpret_cast<const uint8_t*>(&st_);
    out.assign(p, p + sizeof st_);
}

void LinkRollbackGB4::LoadState(const std::vector<uint8_t>& in)
{
    if (in.size() == sizeof st_)
        memcpy(&st_, in.data(), sizeof st_);
    used_.erase(used_.upper_bound(st_.now), used_.end());
}

void LinkRollbackGB4::Changed(int player, int64_t when, const Entry* before, const Entry* after)
{
    (void)player;
    (void)when;
    (void)before;
    (void)after;
    changed_ = true;
}

void LinkRollbackGB4::Received()
{
    if (!changed_)
        return;
    changed_ = false;
    for (const auto& u : used_) {
        Replies replies;
        Gather(u.second.end, replies);
        bool same = true;
        for (int p = 0; p < players_; p++)
            same = same && replies[p] == u.second.replies[p];
        if (same)
            continue;
        stats_.wrong_guesses++;
        GoBack(u.first, "a player's reply");
        break;
    }
}

void LinkRollbackGB4::Prune(int64_t from)
{
    LinkRollbackLog::Prune(from);
    used_.erase(used_.begin(), used_.lower_bound(from));
}

bool LinkRollbackGB4::Settled(int64_t from) const
{
    for (auto it = used_.lower_bound(from); it != used_.end(); ++it)
        for (int p = 0; p < players_; p++)
            if (p != player_ && Known(p) <= it->second.end)
                return false;
    return true;
}
