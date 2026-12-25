#include "core/gba/internal/linkRollbackLog.h"

#include <algorithm>
#include <cstdio>

namespace {

// The messages, each of a player's: passed on by the server as they are.
enum : uint8_t {
    kMsgEntry = 'E',  // u8 player, i64 time, u16 size, the entry
    kMsgGone = 'D',   // u8 player, i64 time: no entry there any more
    kMsgStatus = 'S', // u8 player, i64 firm up to, 4 x u32: changes taken in, by player
};
constexpr size_t kEntryHead = 1 + 1 + 8 + 2;
constexpr size_t kGoneSize = 1 + 1 + 8;
constexpr size_t kStatusSize = 1 + 1 + 8 + 4 * LinkRollbackLog::kMaxPlayers;
// How long before the oldest frame kept what a side did may still matter: a
// wireless entry is due a while after it (linkRollbackRfu.cpp).
constexpr int64_t kKeepTicks = 20 * kRollbackFrameTicks;

}  // namespace

LinkRollbackLog::LinkRollbackLog(int player, int players, const std::vector<LinkStream*>& streams)
    : LinkRollback(player, players, streams)
{
}

void LinkRollbackLog::Tell(int64_t when, const Entry& entry)
{
    log_[player_][when] = entry;
    if (untold_.empty() || untold_.back() != when)
        untold_.push_back(when);
}

void LinkRollbackLog::SendEntry(int64_t when, const Entry& entry)
{
    std::vector<uint8_t> msg{ kMsgEntry, (uint8_t)player_ };
    RollbackPut<int64_t>(msg, when);
    RollbackPut<uint16_t>(msg, (uint16_t)entry.size());
    msg.insert(msg.end(), entry.begin(), entry.end());
    Post(msg);
    NoteChange(player_, when);
}

void LinkRollbackLog::SendGone(int64_t when)
{
    std::vector<uint8_t> msg{ kMsgGone, (uint8_t)player_ };
    RollbackPut<int64_t>(msg, when);
    Post(msg);
    NoteChange(player_, when);
}

void LinkRollbackLog::Commit(int64_t until)
{
    // In the order of time, what is there no more and what is new: the
    // other side goes back for the first of them only.
    size_t done = 0;
    for (;;) {
        const int64_t next = done < untold_.size() ? untold_[done] : kRollbackNever;
        const int64_t old = told_.empty() ? kRollbackNever : told_.begin()->first;
        if (std::min(next, old) >= until)
            break;
        if (old < next) {
            SendGone(old);
            told_.erase(told_.begin());
            continue;
        }
        const Entry& entry = log_[player_][next];
        if (old == next) {
            if (told_.begin()->second != entry)
                SendEntry(next, entry);
            told_.erase(told_.begin());
        } else {
            SendEntry(next, entry);
        }
        done++;
    }
    untold_.erase(untold_.begin(), untold_.begin() + (std::ptrdiff_t)done);
}

void LinkRollbackLog::NoteChange(int player, int64_t when)
{
    open_[player].push_back({ ++changes_[player], when });
    seen_[player][player] = changes_[player];
    seen_[player_][player] = changes_[player];
}

int64_t LinkRollbackLog::Unseen(int player, int side) const
{
    int64_t when = kRollbackNever;
    const uint32_t seen = seen_[side][player];
    for (auto it = open_[player].rbegin(); it != open_[player].rend() && it->number > seen; ++it)
        when = std::min(when, it->when);
    return when;
}

int64_t LinkRollbackLog::Known(int player) const
{
    int64_t known = firm_[player];
    for (int p = 0; p < players_; p++)
        if (p != player)
            known = std::min(known, Unseen(p, player));
    return known;
}

int64_t LinkRollbackLog::Confirmed() const
{
    int64_t final = std::min(Now(), Firm());
    for (int p = 0; p < players_; p++)
        if (p != player_)
            final = std::min(final, Known(p));
    return final;
}

int LinkRollbackLog::MessageSize(const uint8_t* msg, size_t have) const
{
    switch (msg[0]) {
    case kMsgEntry:
        if (have < kEntryHead)
            return 0;
        {
            const size_t size = msg[10] | msg[11] << 8;
            return size > kMaxEntry ? -1 : (int)(kEntryHead + size);
        }
    case kMsgGone:
        return (int)kGoneSize;
    case kMsgStatus:
        return (int)kStatusSize;
    }
    return -1;
}

bool LinkRollbackLog::Handle(int peer, const uint8_t* msg, size_t size)
{
    const uint8_t* const whole = msg;
    const uint8_t type = RollbackGet<uint8_t>(msg);
    const int player = RollbackGet<uint8_t>(msg);
    // A client speaks for itself; the server for all but this one.
    if (player >= players_ || player == player_ || (player_ == 0 && player != peers()[peer].player))
        return End("The link's other side broke the protocol.");
    // The clients hear of each other from the server.
    if (player_ == 0 && players_ > 2)
        Post(std::vector<uint8_t>(whole, whole + size), peer);
    const int64_t when = RollbackGet<int64_t>(msg);
    if (type == kMsgStatus) {
        firm_[player] = when;
        said_firm_[player] = std::max(said_firm_[player], when);
        for (int p = 0; p < kMaxPlayers; p++) {
            const uint32_t seen = RollbackGet<uint32_t>(msg);
            if (p < players_)
                seen_[player][p] = std::max(seen_[player][p], std::min(seen, changes_[p]));
        }
        // What every side has needs no more watching.
        for (int p = 0; p < players_; p++) {
            uint32_t all = changes_[p];
            for (int side = 0; side < players_; side++)
                all = std::min(all, seen_[side][p]);
            while (!open_[p].empty() && open_[p].front().number <= all)
                open_[p].pop_front();
        }
        return true;
    }
    if (when < LearnedTo()) {
        // What was final is not: the two games would go on with different
        // data from there, and neither player be told.
        stats_.late_changes++;
        return End("The link fell out of step with the other player.");
    }
    Log& log = log_[player];
    auto it = log.find(when);
    const Entry before = it != log.end() ? it->second : Entry();
    const bool was = it != log.end();
    NoteChange(player, when);
    if (type == kMsgEntry) {
        msg += 2;
        Entry& entry = log[when];
        entry.assign(msg, whole + size);
        if (!was || before != entry)
            Changed(player, when, was ? &before : nullptr, &entry);
    } else if (was) {
        log.erase(it);
        Changed(player, when, &before, nullptr);
    }
    return true;
}

void LinkRollbackLog::BeginReplay(int64_t from)
{
    Commit(kRollbackNever);
    // A frame's snapshot is taken after what happened at its very start.
    auto it = log_[player_].upper_bound(from);
    told_ = Log(it, log_[player_].end());
    log_[player_].erase(it, log_[player_].end());
}

void LinkRollbackLog::ReplayedFrame()
{
    Commit(Now());
}

void LinkRollbackLog::FinishReplay(int64_t from)
{
    (void)from;
    Commit(kRollbackNever);
}

void LinkRollbackLog::SendStatus()
{
    Commit(kRollbackNever);
    std::vector<uint8_t> msg{ kMsgStatus, (uint8_t)player_ };
    RollbackPut<int64_t>(msg, std::min(Now(), Firm()));
    for (uint32_t seen : seen_[player_])
        RollbackPut<uint32_t>(msg, seen);
    Post(msg);
}

void LinkRollbackLog::Prune(int64_t from)
{
    for (Log& log : log_) {
        // But for the last before: a state holds until the next.
        auto last = log.upper_bound(from - kKeepTicks);
        if (last != log.begin())
            log.erase(log.begin(), std::prev(last));
    }
}

void LinkRollbackLog::DescribeWait() const
{
    for (int p = 0; p < players_; p++) {
        if (p == player_)
            continue;
        fprintf(stderr, " | P%d's log known to %+.1f", p, (double)(Known(p) - Now()) / kRollbackFrameTicks);
        for (int q = 0; q < players_; q++)
            if (q != p && Unseen(q, p) != kRollbackNever)
                fprintf(stderr, ", has not P%d's at %+.1f", q, (double)(Unseen(q, p) - Now()) / kRollbackFrameTicks);
    }
}
