#include "core/gba/internal/linkRollbackGB.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace {

// Half a machine cycle of a Game Boy, in the session's.
constexpr int64_t kHalfCycle = 8;
// A game that waits for another at a link club listens for a moment, then
// clocks a transfer itself, over and over, and two of them meet where one
// clocks as the other listens. Two Game Boys drift into that; two emulated
// ones run at one rate and never would. So a transfer started while the
// other side, which has listened this short a while ago, does not, goes on
// this long at most until it does.
constexpr int64_t kStretch = 2 * kRollbackFrameTicks;

}  // namespace

LinkRollbackGB::LinkRollbackGB(int player, const std::vector<LinkStream*>& streams)
    : LinkRollbackLog(player, 2, streams)
{
}

LinkRollbackLog::Entry LinkRollbackGB::Write(const Port& port)
{
    Entry e;
    RollbackPut<uint8_t>(e, (uint8_t)((port.armed ? 1 : 0) | (port.start ? 2 : 0)));
    RollbackPut<uint8_t>(e, port.byte);
    if (port.start)
        RollbackPut<uint32_t>(e, (uint32_t)port.ticks);
    return e;
}

LinkRollbackGB::Port LinkRollbackGB::Read(const Entry& entry)
{
    Port port;
    if (entry.size() < 2)
        return port;
    const uint8_t* p = entry.data();
    const uint8_t flags = RollbackGet<uint8_t>(p);
    port.armed = flags & 1;
    port.byte = RollbackGet<uint8_t>(p);
    if ((flags & 2) && entry.size() >= 6) {
        port.start = true;
        port.ticks = (int32_t)std::min<uint32_t>(RollbackGet<uint32_t>(p), (uint32_t)kRollbackFrameTicks);
    }
    return port;
}

LinkRollbackGB::Outcome LinkRollbackGB::Resolve(int player, int64_t start, int64_t end, int64_t known) const
{
    const Log& other = log(1 - player);
    Outcome o;
    o.end = end;
    if (known < start)
        return o;
    // Listening as it starts.
    auto it = other.upper_bound(start);
    if (it != other.begin()) {
        const Port port = Read(std::prev(it)->second);
        if (port.armed) {
            o.known = o.met = true;
            o.byte = port.byte;
            return o;
        }
    }
    // Or before it is through.
    for (; it != other.end() && it->first < end; ++it) {
        const Port port = Read(it->second);
        if (port.armed) {
            o.known = it->first <= known;
            o.met = true;
            o.byte = port.byte;
            return o;
        }
    }
    if (known < end)
        return o;
    // Or not at all: does this one wait for it? Where both clock, player
    // 1's does.
    bool listens = false, clocks = false;
    for (auto i = it; i != other.begin();) {
        --i;
        const Port port = Read(i->second);
        listens = listens || port.armed;
        clocks = clocks || (port.start && i->first >= start - kStretch);
        if (i->first < start - kStretch)
            break;
    }
    if (!listens || (player != 0 && clocks)) {
        o.known = true;
        return o;
    }
    const int64_t last = start + kStretch;
    for (; it != other.end() && it->first < last; ++it) {
        const Port port = Read(it->second);
        if (it->first > known)
            break;
        if (port.start && player != 0) {
            o.known = true;
            o.end = std::max(end, it->first);
            return o;
        }
        if (port.armed) {
            o.known = o.met = true;
            o.byte = port.byte;
            o.end = it->first + (end - start);
            return o;
        }
    }
    // It goes on for as long as is known, and what comes then is open.
    o.known = known >= last;
    o.end = o.known ? last : std::max(end, known);
    return o;
}

void LinkRollbackGB::Start(uint8_t byte, int half_cycles)
{
    stats_.transfers += replaying() ? 0 : 1;
    st_.busy = true;
    st_.start = st_.polled = st_.now;
    st_.end = st_.now + half_cycles * kHalfCycle;
    st_.mine = byte;
    st_.armed = false;
    st_.step = LinkGuess::Next(st_.step, st_.now, byte);
    Port port;
    port.start = true;
    port.byte = byte;
    port.ticks = (int32_t)(st_.end - st_.start);
    Tell(st_.now, Write(port));
}

uint8_t LinkRollbackGB::Guess(int64_t start, Used& used, bool* met)
{
    // Whether the other side listens: as the last time that is known.
    *met = true;
    std::vector<LinkGuess::Step> pending;
    for (auto it = used_.begin(); it != used_.end() && it->first < start; ++it) {
        *met = it->second.met;
        if (it->first <= learned_)
            continue;
        LinkGuess::Step step = it->second.step;
        step.theirs = it->second.theirs;
        pending.push_back(step);
    }
    if (used_.empty() || used_.begin()->first >= start)
        *met = guess_.size() > 0;
    const uint16_t byte = guess_.Guess(pending, used.step, &used.votes);
    return *met ? (uint8_t)byte : 0xff;
}

bool LinkRollbackGB::Finish(uint8_t* byte)
{
    if (!st_.busy) {
        *byte = 0xff; // started before the session
        return true;
    }
    Used used;
    used.mine = st_.mine;
    used.natural = st_.end;
    used.step = st_.step;
    used.polled = st_.polled;
    // By the other side's log as it is here, up to where it was ever said to
    // be firm, and not only as far as it is known: run again, this comes out
    // as it did unless that log changed. By what is known, which is less
    // while the other side has yet to take in what this one did, a time said
    // to be firm came out another way when the game went back for something
    // else, and the other side had taken it for final.
    const Outcome o = Resolve(player_, st_.start, st_.end, SaidFirm(1 - player_));
    // It goes on that long at least, whatever comes then.
    if (st_.now < o.end) {
        st_.polled = st_.now;
        return false;
    }
    if (o.known) {
        used.met = o.met;
        used.theirs = o.byte;
        // The votes on it all the same, to learn from.
        bool met;
        (void)Guess(st_.start, used, &met);
    } else {
        used.theirs = Guess(st_.start, used, &used.met);
    }
    RB_TRACE("P%d transfer at %lld (now %lld) %02x got %02x (%s, %s)\n", player_, (long long)st_.start,
        (long long)st_.now, used.mine, used.theirs, used.met ? "met" : "alone", o.known ? "known" : "guessed");
    used.end = st_.now;
    // (A game that waited on while the other side's log changed is late.)
    used.open = !o.known || !Right(used, o);
    used.firm = std::min(used.end, o.end);
    used_[st_.start] = used;
    st_.busy = false;
    *byte = used.theirs;
    return true;
}

bool LinkRollbackGB::Tick(int half_cycles, bool armed, uint8_t byte, uint8_t* received)
{
    st_.now += half_cycles * kHalfCycle;
    if (!armed)
        byte = 0;
    if (armed != st_.armed || byte != st_.byte) {
        st_.armed = armed;
        st_.byte = byte;
        Port port;
        port.armed = armed;
        port.byte = byte;
        Tell(st_.now, Write(port));
    }
    while (incoming_ <= st_.now) {
        auto it = log(1 - player_).find(incoming_);
        if (it == log(1 - player_).end()) {
            FindIncoming();
            continue;
        }
        const Port port = Read(it->second);
        if (st_.now < incoming_ + port.ticks)
            return false;
        const Outcome o = Resolve(1 - player_, incoming_, incoming_ + port.ticks, st_.now);
        if (!o.known || st_.now < o.end)
            return false;
        st_.handled = incoming_;
        FindIncoming();
        if (!o.met || !armed)
            continue;
        leader_ = 1 - player_;
        RB_TRACE("P%d receives %02x at %lld (started %lld) for %02x\n", player_, port.byte, (long long)st_.now,
            (long long)st_.handled, byte);
        *received = port.byte;
        st_.armed = false;
        st_.byte = 0;
        Tell(st_.now, Write(Port()));
        return true;
    }
    return false;
}

void LinkRollbackGB::FindIncoming()
{
    incoming_ = kRollbackNever;
    const Log& other = log(1 - player_);
    for (auto it = other.upper_bound(st_.handled); it != other.end(); ++it) {
        if (Read(it->second).start) {
            incoming_ = it->first;
            return;
        }
    }
}

void LinkRollbackGB::SaveState(std::vector<uint8_t>& out) const
{
    static_assert(std::is_trivially_copyable<State>::value, "copied as bytes");
    const auto* p = reinterpret_cast<const uint8_t*>(&st_);
    out.assign(p, p + sizeof st_);
}

void LinkRollbackGB::LoadState(const std::vector<uint8_t>& in)
{
    if (in.size() == sizeof st_)
        memcpy(&st_, in.data(), sizeof st_);
    for (auto it = used_.begin(); it != used_.end();)
        it = it->second.end > st_.now ? used_.erase(it) : std::next(it);
    FindIncoming();
}

void LinkRollbackGB::Changed(int player, int64_t when, const Entry* before, const Entry* after)
{
    (void)player;
    // A transfer of its that comes to this side's game at its end. What the
    // change is to this side's own transfers, Received() finds.
    for (const Entry* entry : { before, after }) {
        if (!entry)
            continue;
        const Port port = Read(*entry);
        if (port.start && when + port.ticks <= st_.now)
            GoBack(when + port.ticks, "a transfer");
    }
    FindIncoming();
}

bool LinkRollbackGB::Right(const Used& used, const Outcome& o) const
{
    // It ends the first time the game asks from then on.
    return o.met == used.met && o.byte == used.theirs && used.polled < o.end && used.end >= o.end;
}

void LinkRollbackGB::Received()
{
    const int64_t known = Known(1 - player_);
    // The final ones are right, and the log they went by may be gone.
    for (auto it = used_.upper_bound(learned_); it != used_.end() && it->first <= known; ++it) {
        const int64_t start = it->first;
        const Used& used = it->second;
        const Outcome o = Resolve(player_, start, used.natural, known);
        if (!o.known) {
            // Going on yet, as far as is known: it is not over for the game.
            if (used.end < o.end) {
                GoBack(used.end, "a transfer that waits");
                break;
            }
            continue;
        }
        if (Right(used, o))
            continue;
        stats_.wrong_guesses++;
        RB_TRACE("P%d transfer at %lld got %02x, not %02x\n", player_, (long long)start, o.byte, used.theirs);
        GoBack(std::min(used.end, o.end), "a wrong guess");
        break;
    }
    // What the game used goes by the other side's log as it is here now, or
    // it is open, also where it was right before: the log may have changed
    // since, too recently to go back for (the other side is not known to
    // have what this one did before). It has no way to tell that from what
    // this side says it has taken in, and took such a time for final: the
    // game went back there later, and the two histories differed for good.
    const int64_t said = SaidFirm(1 - player_);
    for (auto it = used_.upper_bound(learned_); it != used_.end(); ++it) {
        const Outcome o = Resolve(player_, it->first, it->second.natural, said);
        it->second.open = !o.known || !Right(it->second, o);
        it->second.firm = std::min(it->second.end, o.end);
    }
}

int64_t LinkRollbackGB::Firm() const
{
    for (auto it = used_.upper_bound(learned_); it != used_.end(); ++it)
        if (it->second.open)
            return it->second.firm;
    // One that goes on past its end does by the other side's log too, which
    // may have changed since: it may be over already. Not to say how far it
    // is known to go on, but only where it began to, had two sides that both
    // clocked wait for each other for good.
    if (st_.busy && st_.now > st_.end)
        return std::min(st_.now, Resolve(player_, st_.start, st_.end, SaidFirm(1 - player_)).end);
    return st_.now;
}

void LinkRollbackGB::LearnFinal()
{
    const int64_t final = Confirmed();
    for (auto it = used_.upper_bound(learned_); it != used_.end() && it->second.end < final; ++it) {
        learned_ = it->first;
        if (!it->second.met)
            continue;
        leader_ = player_;
        LinkGuess::Step step = it->second.step;
        step.theirs = it->second.theirs;
        guess_.Final(step, &it->second.votes);
    }
}

void LinkRollbackGB::Prune(int64_t from)
{
    LinkRollbackLog::Prune(from);
    // But for the last, which tells whether the other side listens.
    while (used_.size() > 1) {
        auto it = used_.begin();
        if (it->first > learned_ || it->second.end >= from)
            break;
        if (RollbackTraceLevel() == 2)
            fprintf(stderr, "final %lld %02x %02x\n", (long long)it->first, it->second.mine, it->second.theirs);
        used_.erase(it);
    }
}

bool LinkRollbackGB::Settled(int64_t from) const
{
    if (st_.busy)
        return false;
    const int64_t known = Known(1 - player_);
    for (const auto& u : used_)
        if (u.second.end >= from && !Resolve(player_, u.first, u.second.natural, known).known)
            return false;
    return true;
}
