#include "core/gba/internal/linkRollback.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <SFML/System/Sleep.hpp>

#include "core/base/port.h"
#include "core/gba/gba.h"
#include "core/gba/internal/gbaLinkStream.h"

namespace {

constexpr int64_t kFrameTicks = 280896;
constexpr double kTicksPerMs = 16777.216;
// Frames of snapshots kept: more than the longest window, the frame being
// run and the frames run to catch up on top of it (over a 400 ms round trip
// a side went back 62).
constexpr size_t kHistoryFrames = 72;
constexpr int kMinWindow = 10, kMaxWindow = 56;
// A transfer's length at each of the four speeds, two players (gbaLink.cpp's
// trtimeend[0]).
constexpr int64_t kTransferTicks[4] = { 72527, 18132, 12088, 6044 };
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
// Transfers further apart than this (a quarter of a frame) are in two
// bursts.
constexpr int64_t kBurstGap = 280896 / 4;
// A transfer starts at the next multiple of this many ticks (61 us) after
// the game asks for it. A game's code takes a few cycles more or less to
// get to its next transfer depending on what the last one brought, so a
// transfer the master guessed wrong moved every one after it by a few ticks
// when run again, and each move makes them other transfers to the slave, to
// be answered again: with the grid they stay where they were unless the
// difference crosses a line. Both sides have the transfer at the same time,
// so it is to the games as if the master had asked that much later, and the
// transfer took up to a sixth longer at the highest speed. Emerald, FFTA
// and Advance Wars run the same up to 8192 and fail to link from 16384;
// 4096 waits a quarter less than 1024, which is not worth the margin.
constexpr int64_t kStartGrid = 1024;
// How far behind the other side (estimated, in frames) a side runs a frame
// more to catch up: past the estimate's own error, which is about a frame.
constexpr double kCatchUpFrames = 1.5;
// How far the slave trails the master beyond the way from it, in frames:
// the estimate's error again, so that a transfer is seldom late.
constexpr double kSlaveLagFrames = 1.5;
constexpr double kFrameMs = 1000.0 / 59.7275;
// A host that waits this long on average (ms) between frame calls, or in
// its sound driver, paces them.
constexpr double kPacedIdleMs = 5.0;
constexpr int64_t kNever = INT64_MAX;

// VBAM_ROLLBACK_TRACE=1: what the rollback link does, to stderr; 2: only
// the transfers as they become final, which must be the same on both sides.
int TraceLevel()
{
    static const int level = getenv("VBAM_ROLLBACK_TRACE") ? atoi(getenv("VBAM_ROLLBACK_TRACE")) : 0;
    return level;
}
bool Tracing()
{
    return TraceLevel() == 1;
}
#define RB_TRACE(...)                                  \
    do {                                               \
        if (Tracing())                                 \
            fprintf(stderr, "rollback: " __VA_ARGS__); \
    } while (0)

// The messages: a type byte, then fixed fields, little-endian.
enum : uint8_t {
    kMsgTransfer = 'T', // master: u32 index, i64 start, u16 word, u8 speed
    kMsgTruncate = 'X', // master: u32 index: transfers from it on are void
    kMsgReply = 'R',    // slave: u32 index, u16 word, u64 ReplyKey
    kMsgHorizon = 'H',  // i64 now, i64 final, u32 wall, u32 echo, u32 held
    kMsgGoodbye = 'G',
    kMsgPins = 'P',     // i64 time, u16 RCNT: the game wrote it then
    kMsgPinsVoid = 'Q', // i64 time: the pins sent for it and later are void
};

size_t MessageSize(uint8_t type)
{
    switch (type) {
    case kMsgTransfer:
        return 16;
    case kMsgTruncate:
        return 5;
    case kMsgReply:
        return 23;
    case kMsgHorizon:
        return 29;
    case kMsgGoodbye:
        return 1;
    case kMsgPins:
        return 11;
    case kMsgPinsVoid:
        return 9;
    }
    return 0;
}

template <typename T>
void PutLE(std::vector<uint8_t>& v, T x)
{
    for (size_t i = 0; i < sizeof(T); i++)
        v.push_back((uint8_t)((uint64_t)x >> (8 * i)));
}

template <typename T>
T GetLE(const uint8_t*& p)
{
    uint64_t x = 0;
    for (size_t i = 0; i < sizeof(T); i++)
        x |= (uint64_t)p[i] << (8 * i);
    p += sizeof(T);
    return (T)x;
}

// The hash of the transfers up to one, both sides alike.
uint64_t Mix(uint64_t h, int64_t start, uint16_t word, uint8_t speed)
{
    h ^= (uint64_t)start * 0x9E3779B97F4A7C15ull;
    h = (h ^ (h >> 29)) * 0xBF58476D1CE4E5B9ull;
    h ^= (((uint64_t)word << 8) | speed) + 0x94D049BB133111EBull;
    h = (h ^ (h >> 32)) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}

constexpr uint64_t kChainStart = 0x5642414d524f4c4cull; // "VBAMROLL"

// What a slave's word in a transfer depends on: the history before it and
// when it starts, not the master's word in it, which the two latch at the
// same instant. A master that went back and starts the transfer again at
// the same time, with another word, takes the answer it had.
uint64_t ReplyKey(uint64_t chain_before, int64_t start, uint8_t speed)
{
    return Mix(chain_before, start, 0, (uint8_t)(speed | 0x80));
}

uint16_t Reg(GBA& gba, uint32_t addr)
{
    return READ16LE(&gba.g_ioMem[addr]);
}

void SetReg(GBA& gba, uint32_t addr, uint16_t value)
{
    WRITE16LE(&gba.g_ioMem[addr], value);
}

// Which of the other side's pins each pin is wired to: SC to SC, SD to SD,
// SI to its SO and SO to its SI.
constexpr int kPeerPin[4] = { 0, 1, 3, 2 };

// A side's RCNT in General-Purpose mode with its input pins as the other
// side's RCNT drives them (pulled up where it does not): gbaLink.cpp's
// GpMergeInputs() for two.
uint16_t MergePins(uint16_t mine, uint16_t peer)
{
    for (int pin = 0; pin < 4; pin++) {
        if (mine & (1 << (pin + 4)))
            continue; // an output reads its own latch
        int level = 1;
        if ((peer >> 14) == 2 && (peer & (1 << (kPeerPin[pin] + 4))))
            level = (peer >> kPeerPin[pin]) & 1;
        mine = (uint16_t)((mine & ~(1 << pin)) | (level << pin));
    }
    return mine;
}

}  // namespace

LinkRollback::LinkRollback(int player, LinkStream& stream)
    : player_(player)
    , stream_(stream)
    , back_to_(kNever)
{
    st_.chain = kChainStart;
    stream_.GiveUpAfter(kGoneSeconds);
}

bool LinkRollback::TakeHeldUp()
{
    if (!held_up_ || (held_up_told_ && WallMs() - held_up_told_ < kHeldUpTellMs))
        return false;
    held_up_told_ = WallMs();
    return true;
}

LinkRollback::~LinkRollback() = default;

void LinkRollback::SaveState(std::vector<uint8_t>& out) const
{
    out.resize(sizeof st_);
    memcpy(out.data(), &st_, sizeof st_);
}

void LinkRollback::LoadState(const std::vector<uint8_t>& in)
{
    if (in.size() == sizeof st_)
        memcpy(&st_, in.data(), sizeof st_);
    if (player_ != 0)
        return;
    // The transfers from here on are started again as the frames run.
    for (auto it = mx_.lower_bound(st_.next); it != mx_.end(); ++it) {
        it->second.started = false;
        it->second.used = false;
    }
    if (st_.busy) {
        auto it = mx_.find(st_.cur);
        if (it != mx_.end())
            it->second.used = false;
    }
}

void LinkRollback::Start(GBA& gba, uint16_t value)
{
    const uint16_t rcnt = Reg(gba, COMM_RCNT);
    if ((rcnt & 0x8000) || (value & 0x3000) != 0x2000) {
        // Not multiplayer: no transfer travels (as the socket cable).
        gba.SioStandaloneSiocntWrite(value);
        return;
    }
    const bool start = (value & 0x80) && player_ == 0 && !st_.busy;
    // Start, the ID and SI are read-only, and start is a pulse.
    value &= 0xff4b;
    if (player_)
        value |= (uint16_t)(st_.busy ? (Reg(gba, COMM_SIOCNT) & 4) : 4);
    if (start) {
        BeginTransfer(gba, value);
        value &= ~0x40;
    }
    value |= (st_.busy ? 1 : 0) << 7;
    value |= (player_ && !st_.busy) ? 0x0c : 0x08; // SD high, SI low on the master
    value |= (uint16_t)(player_ << 4);
    SetReg(gba, COMM_SIOCNT, value);
    if (player_)
        SetReg(gba, COMM_RCNT, st_.busy ? 6 : 7);
    else
        SetReg(gba, COMM_RCNT, st_.busy ? 2 : 3);
}

void LinkRollback::BeginTransfer(GBA& gba, uint16_t siocnt)
{
    const uint32_t n = st_.next++;
    const uint16_t word = Reg(gba, COMM_SIODATA8);
    const uint8_t speed = siocnt & 3;
    // On the grid: see kStartGrid.
    const int64_t start = (st_.now + kStartGrid - 1) / kStartGrid * kStartGrid;
    const uint64_t key = ReplyKey(st_.chain, start, speed);
    st_.chain = Mix(st_.chain, start, word, speed);

    MasterTransfer& t = mx_[n];
    t.start = start;
    t.end = start + kTransferTicks[speed];
    t.word = word;
    t.speed = speed;
    t.chain = st_.chain;
    t.key = key;
    t.started = true;
    t.used = false;
    // The slave's newest answer is to this history: it does not send it
    // again. Its answer is the one to the history it has, and it has this
    // one: it was told of it before, answered, and what it was told since
    // came to the same. Where the answer came while another, to the
    // history this side then had, was held, it was not taken; the master
    // then waited here for an answer the slave had already given, for
    // good.
    if (!(t.replied && t.reply_chain == key) && t.last_replied && t.last_chain == key) {
        t.replied = true;
        t.reply_word = t.last_word;
        t.reply_chain = key;
    }
    {
        // Its place in the burst: games send a packet a frame, a word a
        // transfer, and what the slave sends depends on the place.
        int64_t before = pruned_start_;
        int pos = pruned_pos_;
        if (auto it = mx_.find(n - 1); n > 0 && it != mx_.end()) {
            before = it->second.start;
            pos = it->second.pos;
        }
        t.pos = (uint8_t)(start - before > kBurstGap ? 0 : std::min(pos + 1, kPositions - 1));
    }
    if (!t.sent || t.sent_start != t.start || t.sent_word != word || t.sent_speed != speed)
        SendTransfer(n, t);
    RB_TRACE("P%d start #%u at %lld word %04x speed %d%s wall %u\n", player_, n, (long long)t.start,
        word, speed, replaying_ ? " (again)" : "", WallMs());
    if (!replaying_) {
        stats_.transfers++;
        Flush();
    }

    st_.busy = true;
    st_.cur = n;
    st_.cur_start = t.start;
    st_.cur_end = t.end;
    st_.cur_master = word;
    SetReg(gba, COMM_SIOMULTI0, word);
    SetReg(gba, COMM_SIOMULTI1, 0xffff);
    SetReg(gba, COMM_SIOMULTI2, 0xffff);
    SetReg(gba, COMM_SIOMULTI3, 0xffff);
}

uint16_t LinkRollback::LastReply(uint32_t n) const
{
    auto it = mx_.lower_bound(n);
    while (it != mx_.begin()) {
        --it;
        if (it->second.replied)
            return it->second.reply_word;
    }
    return last_reply_;
}

uint16_t LinkRollback::Candidate(int which, uint32_t n) const
{
    switch (which) {
    case kGuessMasterWord: {
        auto it = mx_.find(n);
        return it != mx_.end() ? it->second.word : 0xffff;
    }
    case kGuessMasterBefore: {
        auto it = mx_.find(n - 1);
        return n > 0 && it != mx_.end() ? it->second.word : 0xffff;
    }
    case kGuessHint: {
        auto it = mx_.find(n);
        if (it != mx_.end() && Hinted(it->second))
            return it->second.hint_word;
        break;
    }
    case kGuessSamePlace: {
        // The slave's word in the same place of the burst before.
        auto it = mx_.find(n);
        if (it == mx_.end() || n < (uint32_t)it->second.pos + 1)
            break;
        const int pos = it->second.pos;
        auto last = mx_.find(n - pos - 1); // the burst before's last
        if (last == mx_.end() || last->second.pos < pos)
            break;
        auto same = mx_.find(n - pos - 1 - (last->second.pos - pos));
        if (same == mx_.end() || same->second.pos != pos)
            break;
        const MasterTransfer& t = same->second;
        if (t.replied && t.reply_chain == t.key)
            return t.reply_word;
        if (t.used)
            return t.used_word;
        break;
    }
    }
    return LastReply(n);
}

uint64_t LinkRollback::Context(uint32_t n) const
{
    auto master = [this](uint32_t i) -> uint64_t {
        auto it = mx_.find(i);
        return it != mx_.end() ? it->second.word : 0xffff;
    };
    // The slave's word in the transfer before, as this history has it.
    uint64_t slave = 0xffff;
    if (auto it = mx_.find(n - 1); n > 0 && it != mx_.end()) {
        const MasterTransfer& t = it->second;
        slave = t.replied && t.reply_chain == t.key ? t.reply_word : t.used ? t.used_word : LastReply(n - 1);
    }
    uint64_t pos = 0;
    if (auto it = mx_.find(n); it != mx_.end())
        pos = it->second.pos;
    return (master(n - 2) << 48 | master(n - 1) << 32 | slave << 16 | master(n))
        ^ (pos + 1) * 0x9E3779B97F4A7C15ull;
}

void LinkRollback::Learn(uint32_t n, uint16_t word)
{
    if (n < 2)
        return;
    if (seen_.size() > 65536)
        seen_.clear(); // a game that never repeats itself
    Seen& s = seen_[Context(n)];
    int slot = 0;
    for (int i = 0; i < 3; i++) {
        if (s.count[i] && s.word[i] == word) {
            s.count[i]++;
            return;
        }
        if (s.count[i] < s.count[slot])
            slot = i;
    }
    s.word[slot] = word;
    s.count[slot] = 1;
}

uint16_t LinkRollback::Guess(uint32_t n) const
{
    if (auto it = mx_.find(n); it != mx_.end() && Hinted(it->second)) {
        // The slave's word in another history, unless a rule does better
        // in this place: a word that goes with the rest of the history as
        // this side has it (a checksum of both sides' words) is worth
        // more than a true one that does not.
        const double* score = score_[it->second.pos];
        bool best = score[kGuessHint] > 0.5;
        for (int i = 0; i < kGuessHint; i++)
            if (score[i] > score[kGuessHint] + 0.01)
                best = false;
        if (best)
            return it->second.hint_word;
    }
    if (auto it = seen_.find(Context(n)); n >= 2 && it != seen_.end()) {
        int best = 0;
        for (int i = 1; i < 3; i++)
            if (it->second.count[i] > it->second.count[best])
                best = i;
        if (it->second.count[best]) {
            RB_TRACE("P0 guess #%u table %04x (%u/%u/%u)\n", n, it->second.word[best],
                it->second.count[0], it->second.count[1], it->second.count[2]);
            return it->second.word[best];
        }
    }
    // Whichever way of guessing has lately been right most: games' link
    // protocols differ (Pokémon's slave mostly answers with the master's
    // own word, others repeat their last).
    int pos = 0;
    if (auto it = mx_.find(n); it != mx_.end())
        pos = it->second.pos;
    int best = kGuessLastReply;
    for (int i = 1; i < kGuessHint; i++)
        if (score_[pos][i] > score_[pos][best] + 0.01)
            best = i;
    RB_TRACE("P0 guess #%u rule %d place %d scores %.2f %.2f %.2f %.2f hint %.2f\n", n, best, pos,
        score_[pos][0], score_[pos][1], score_[pos][2], score_[pos][3], score_[pos][4]);
    return Candidate(best, n);
}

void LinkRollback::Score(uint32_t n, uint16_t word)
{
    int pos = 0;
    if (auto it = mx_.find(n); it != mx_.end())
        pos = it->second.pos;
    for (int i = 0; i < kGuesses; i++) {
        if (i == kGuessHint && !(mx_.count(n) && Hinted(mx_.at(n))))
            continue; // no hint to score
        score_[pos][i] = score_[pos][i] * 0.9 + (Candidate(i, n) == word ? 0.1 : 0.0);
    }
}

void LinkRollback::CompleteTransfer(GBA& gba)
{
    uint16_t slave_word = st_.cur_slave;
    if (player_ == 0) {
        MasterTransfer& t = mx_[st_.cur];
        if (t.replied && t.reply_chain == t.key)
            slave_word = t.reply_word;
        else
            slave_word = Guess(st_.cur);
        t.used = true;
        t.used_word = slave_word;
        RB_TRACE("P0 complete #%u at %lld slave %04x (%s)\n", st_.cur, (long long)st_.now,
            slave_word, t.replied && t.reply_chain == t.key ? "known" : "guessed");
    } else {
        st_.next++;
        if (st_.cur_absent) {
            st_.busy = false;
            return;
        }
    }
    if (Reg(gba, COMM_SIOCNT) & 0x4000)
        gba.CPURaiseSioIRQ();
    SetReg(gba, COMM_SIOCNT, (uint16_t)((Reg(gba, COMM_SIOCNT) & 0xff0f) | (player_ << 4)));
    SetReg(gba, COMM_SIOMULTI0, st_.cur_master);
    SetReg(gba, COMM_SIOMULTI1, slave_word);
    SetReg(gba, COMM_SIOMULTI2, 0xffff);
    SetReg(gba, COMM_SIOMULTI3, 0xffff);
    st_.busy = false;
}

void LinkRollback::SendPins(int64_t when, uint16_t rcnt)
{
    out_.push_back(kMsgPins);
    PutLE<int64_t>(out_, when);
    PutLE<uint16_t>(out_, rcnt);
}

void LinkRollback::TellPins(GBA& gba, uint16_t rcnt)
{
    (void)gba;
    // Entering the mode, a change in it and leaving it (as the socket
    // cable's GpSocketRcntWritten()).
    if (rcnt == st_.pins || ((rcnt >> 14) != 2 && (st_.pins >> 14) != 2))
        return;
    st_.pins = rcnt;
    pins_out_[st_.now] = rcnt;
    RB_TRACE("P%d pins %04x at %lld%s\n", player_, rcnt, (long long)st_.now, replaying_ ? " (again)" : "");
    // Frames run again tell theirs once they are all run, if they differ
    // (Rollback()).
    if (!replaying_) {
        SendPins(st_.now, rcnt);
        Flush();
    }
}

void LinkRollback::PinsWritten(GBA& gba, uint16_t rcnt)
{
    st_.pins_begun = true;
    TellPins(gba, rcnt);
    // A read right after the write sees the other side's pins.
    ReadPins(gba, false);
}

bool LinkRollback::PeerDrivesPins() const
{
    return !pins_in_.empty() && (pins_in_.rbegin()->second >> 14) == 2 && (pins_in_.rbegin()->second & 0xf0);
}

void LinkRollback::ReadPins(GBA& gba, bool interrupt)
{
    const uint16_t rcnt = Reg(gba, COMM_RCNT);
    in_pins_ = (rcnt >> 14) == 2;
    if (!in_pins_)
        return;
    pins_read_ = std::max(pins_read_, st_.now);
    uint16_t peer = 0;
    if (auto it = pins_in_.upper_bound(st_.now); it != pins_in_.begin())
        peer = std::prev(it)->second;
    const uint16_t merged = MergePins(rcnt, peer);
    if (merged != rcnt)
        SetReg(gba, COMM_RCNT, merged);
    if (!interrupt)
        return;
    // SI, an input, falling with the interrupt enabled. Not from the
    // write itself (as the socket cable's GpCommitMerged()).
    const bool si = (merged >> 2) & 1;
    if ((merged & 0x0100) && !(merged & 0x40) && st_.si_valid && st_.si && !si)
        gba.CPURaiseSioIRQ();
    st_.si = si;
    st_.si_valid = true;
}

void LinkRollback::GoBackForPins(int64_t when)
{
    // Not for a game that was not reading them then.
    if (when > st_.now || when > pins_read_)
        return;
    // Further back than the frames kept (a side that ran on alone while
    // the other's game was not driving its pins): from the oldest. The
    // pins are each game's own view of the other, not a history the two
    // must agree on.
    if (history_ && !frames_.empty()) {
        auto it = frames_.find(history_->oldest());
        if (it != frames_.end() && when <= it->second.first)
            when = it->second.first + 1;
    }
    GoBack(when, "the pins");
}

void LinkRollback::Update(GBA& gba, int ticks)
{
    if (!st_.pins_begun) {
        // An RCNT from before the session.
        st_.pins_begun = true;
        TellPins(gba, Reg(gba, COMM_RCNT));
    }
    st_.now += ticks;
    ReadPins(gba, true);
    if (player_ == 0) {
        if (st_.busy && st_.now >= st_.cur_end)
            CompleteTransfer(gba);
        return;
    }
    for (;;) {
        if (st_.busy) {
            if (st_.now < st_.cur_end)
                return;
            CompleteTransfer(gba);
            continue;
        }
        auto it = sx_.find(st_.next);
        if (it == sx_.end() || it->second.start > st_.now)
            return;
        SlaveTransfer& t = it->second;
        // The slave's word goes on the cable as the transfer starts. With
        // the game's port in another mode (General-Purpose at boot, or
        // between two sessions) it is off the chain: the master's transfer
        // completes all the same and reads 0xffff, and this game sees
        // nothing of it (as the socket cable's SendNotTakingPart()).
        const bool absent = (Reg(gba, COMM_RCNT) & 0x8000) || (Reg(gba, COMM_SIOCNT) & 0x3000) != 0x2000;
        const uint16_t word = absent ? 0xffff : Reg(gba, COMM_SIODATA8);
        RB_TRACE("P1 transfer #%u at %lld (now %lld) master %04x slave %04x wall %u\n", st_.next,
            (long long)t.start, (long long)st_.now, t.word, word, WallMs());
        const uint64_t key = ReplyKey(st_.chain, t.start, t.speed);
        st_.chain = Mix(st_.chain, t.start, t.word, t.speed);
        if (!t.replied || t.reply_word != word || t.reply_chain != key) {
            t.replied = true;
            t.reply_word = word;
            t.reply_chain = key;
            out_.push_back(kMsgReply);
            PutLE<uint32_t>(out_, st_.next);
            PutLE<uint16_t>(out_, word);
            PutLE<uint64_t>(out_, key);
            PutLE<int64_t>(out_, t.start);
            if (!replaying_)
                Flush();
        }
        st_.busy = true;
        st_.cur = st_.next;
        st_.cur_start = t.start;
        st_.cur_end = t.start + kTransferTicks[t.speed & 3];
        st_.cur_master = t.word;
        st_.cur_slave = word;
        st_.cur_absent = absent;
        if (!absent) {
            SetReg(gba, COMM_SIOMULTI0, t.word);
            SetReg(gba, COMM_SIOCNT, Reg(gba, COMM_SIOCNT) | 0x80);
        }
    }
}

void LinkRollback::SendTransfer(uint32_t n, const MasterTransfer& t)
{
    out_.push_back(kMsgTransfer);
    PutLE<uint32_t>(out_, n);
    PutLE<int64_t>(out_, t.start);
    PutLE<uint16_t>(out_, t.word);
    PutLE<uint8_t>(out_, t.speed);
    MasterTransfer& m = mx_[n];
    m.sent = true;
    m.sent_start = t.start;
    m.sent_word = t.word;
    m.sent_speed = t.speed;
}

void LinkRollback::SendHorizon()
{
    const uint32_t wall = WallMs();
    out_.push_back(kMsgHorizon);
    PutLE<int64_t>(out_, st_.now);
    PutLE<int64_t>(out_, Confirmed());
    PutLE<uint32_t>(out_, wall);
    PutLE<uint32_t>(out_, peer_wall_);
    PutLE<uint32_t>(out_, peer_wall_ ? wall - peer_wall_rx_ : 0);
}

bool LinkRollback::Flush()
{
    if (out_.empty())
        return !ended_;
    const bool ok = stream_.Send(out_.data(), out_.size());
    out_.clear();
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
    out_.push_back(kMsgGoodbye);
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

bool LinkRollback::Handle(const uint8_t* msg)
{
    const uint8_t type = *msg++;
    switch (type) {
    case kMsgTransfer: {
        if (player_ == 0)
            return End("The link's other side broke the protocol.");
        const uint32_t n = GetLE<uint32_t>(msg);
        const int64_t start = GetLE<int64_t>(msg);
        const uint16_t word = GetLE<uint16_t>(msg);
        const uint8_t speed = GetLE<uint8_t>(msg);
        int64_t when = start;
        auto it = sx_.find(n);
        if (it != sx_.end()) {
            SlaveTransfer& t = it->second;
            if (t.start == start && t.word == word && t.speed == speed)
                return true;
            when = std::min(when, t.start);
        }
        SlaveTransfer& t = sx_[n];
        t.start = start;
        t.word = word;
        t.speed = speed;
        // In this side's past: it ran as if it was not there, or other.
        if (when <= st_.now)
            GoBack(when, "a transfer");
        return true;
    }
    case kMsgTruncate: {
        if (player_ == 0)
            return End("The link's other side broke the protocol.");
        const uint32_t n = GetLE<uint32_t>(msg);
        for (auto it = sx_.lower_bound(n); it != sx_.end();) {
            if (it->second.start <= st_.now)
                GoBack(it->second.start, "transfers voided");
            it = sx_.erase(it);
        }
        return true;
    }
    case kMsgReply: {
        if (player_ != 0)
            return End("The link's other side broke the protocol.");
        const uint32_t n = GetLE<uint32_t>(msg);
        const uint16_t word = GetLE<uint16_t>(msg);
        const uint64_t chain = GetLE<uint64_t>(msg);
        const int64_t start = GetLE<int64_t>(msg);
        if (!mx_.empty() && n < mx_.begin()->first)
            return true; // long final
        MasterTransfer& t = mx_[n];
        RB_TRACE("P0 reply #%u %04x %s wall %u\n", n, word, chain == t.key ? "valid" : "other",
            WallMs());
        // An answer to this history stays: the slave's word for it is
        // what it is, whatever history the slave has gone on to since (one
        // this side has left again, with its answers still on their way).
        // Taking the later answer for it made the transfer unconfirmed
        // again, behind where the slave had been told the history was
        // final.
        const bool known = t.started && t.replied && t.reply_chain == t.key;
        t.last_replied = true;
        t.last_word = word;
        t.last_chain = chain;
        if (chain == t.key || !known) {
            t.replied = true;
            t.reply_word = word;
            t.reply_chain = chain;
        }
        if (chain != t.key) {
            // An answer to another history: a guess, where that has done
            // better than the others.
            t.hinted = true;
            t.hint_word = word;
            t.hint_start = start;
            if (!known && t.started && t.used && Guess(n) != t.used_word) {
                stats_.hints++;
                GoBack(t.end, "a hint");
            }
        }
        // An answer to the history as it ran, and not the word guessed.
        if (t.used && chain == t.key && word != t.used_word) {
            stats_.wrong_guesses++;
            if (TraceLevel() == 4)
                fprintf(stderr, "wrong #%u at %+.1f: master %04x guessed %04x slave %04x%s\n", n,
                    (double)(t.start - st_.now) / kFrameTicks, t.word, t.used_word, word,
                    t.reguessed ? " (again)" : "");
            t.reguessed = true;
            GoBack(t.end, "a wrong guess");
        }
        return true;
    }
    case kMsgHorizon: {
        peer_now_ = GetLE<int64_t>(msg);
        peer_final_ = GetLE<int64_t>(msg);
        peer_wall_ = GetLE<uint32_t>(msg);
        const uint32_t echo = GetLE<uint32_t>(msg);
        const uint32_t held = GetLE<uint32_t>(msg);
        const uint32_t wall = WallMs();
        // What was sent before or during a stop of either side waited to
        // be read until its end, which is no round trip: only what this
        // side has sent since tells one. (Taken for one, each of the
        // messages a pause of 5 seconds had held up put more than half a
        // second on the estimate, and the window and the frames run to
        // catch up went by that.)
        if (wall - peer_wall_rx_ >= kQuietMs)
            stop_ended_ = wall;
        peer_wall_rx_ = wall;
        if (echo && (int32_t)(echo - stop_ended_) >= 0) {
            const double rtt = (double)(int32_t)(wall - echo - held);
            if (rtt >= 0 && rtt < 10000)
                rtt_ms_ = rtt_ms_ > 0 ? rtt_ms_ * 0.875 + rtt * 0.125 : rtt;
        }
        return true;
    }
    case kMsgPins: {
        const int64_t when = GetLE<int64_t>(msg);
        const uint16_t rcnt = GetLE<uint16_t>(msg);
        pins_in_[when] = rcnt;
        RB_TRACE("P%d peer's pins %04x at %lld (now %lld)\n", player_, rcnt, (long long)when,
            (long long)st_.now);
        GoBackForPins(when);
        return true;
    }
    case kMsgPinsVoid: {
        const int64_t when = GetLE<int64_t>(msg);
        auto it = pins_in_.lower_bound(when);
        if (it != pins_in_.end()) {
            GoBackForPins(it->first);
            pins_in_.erase(it, pins_in_.end());
        }
        return true;
    }
    case kMsgGoodbye:
        return End("The other player closed the link.");
    }
    return End("The link's other side broke the protocol.");
}

bool LinkRollback::Receive()
{
    if (!stream_.Pump())
        return End("The other player disconnected.");
    while (stream_.Buffered() > 0) {
        const size_t size = MessageSize(stream_.Data()[0]);
        if (size == 0) {
            RB_TRACE("P%d unknown message %02x (%zu bytes in)\n", player_, stream_.Data()[0],
                stream_.Buffered());
            return End("The link's other side broke the protocol.");
        }
        if (stream_.Buffered() < size)
            break;
        if (!Handle(stream_.Data()))
            return false;
        stream_.Consume(size);
    }
    return !ended_;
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

// Learns from the transfers that have become final, and scores how the
// guesses would have done on them. Not from every answer as it comes: an
// answer to a history that had a wrong guess in it (the master's words
// after it were not what they came to be) taught the table that history's
// words, and it guessed them again.
void LinkRollback::LearnFinal()
{
    if (player_ != 0)
        return;
    for (auto it = mx_.lower_bound(learned_); it != mx_.end(); ++it) {
        const MasterTransfer& t = it->second;
        if (!(t.started && t.used && t.replied && t.reply_chain == t.key
                && t.reply_word == t.used_word))
            break;
        Score(it->first, t.reply_word);
        Learn(it->first, t.reply_word);
        learned_ = it->first + 1;
    }
}

int64_t LinkRollback::Confirmed() const
{
    if (player_ != 0)
        return std::min(st_.now, peer_final_);
    // Reading pins the other side's game drives, this side's history is
    // final as far as the other side has run: what it writes to them next
    // has a later time.
    const int64_t now = in_pins_ && PeerDrivesPins() ? std::min(st_.now, peer_now_) : st_.now;
    for (const auto& [n, t] : mx_) {
        if (!t.started)
            break;
        if (!t.used)
            continue; // in progress
        if (!(t.replied && t.reply_chain == t.key && t.reply_word == t.used_word))
            return std::min(t.end, now);
    }
    return now;
}

void LinkRollback::TraceWait() const
{
    const int64_t final = Confirmed();
    fprintf(stderr, "wait P%d: frame %lld lag %.1f window %d rtt %.0f | peer now %+.1f final %+.1f",
        player_, (long long)frame_, (double)(st_.now - final) / kFrameTicks, Window(), rtt_ms_,
        (double)(peer_now_ - st_.now) / kFrameTicks, (double)(peer_final_ - st_.now) / kFrameTicks);
    if (player_ == 0) {
        for (const auto& [n, t] : mx_) {
            if (!t.started || !t.used || (t.replied && t.reply_chain == t.key && t.reply_word == t.used_word))
                continue;
            fprintf(stderr, " | #%u at %+.1f: %s", n, (double)(t.start - st_.now) / kFrameTicks,
                !t.replied ? "no reply" : t.reply_chain != t.key ? "reply to another history" : "guessed wrong");
            break;
        }
    }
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
    const int frames = (int)std::ceil((rtt_ms_ * 4 + 60) / (1000.0 / 60));
    return std::max(kMinWindow, std::min(kMaxWindow, frames));
}

bool LinkRollback::Rollback(GBA& gba, const std::function<void(int)>& run_frame)
{
    (void)gba;
    const int64_t when = back_to_;
    back_to_ = kNever;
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
            "%lld now %lld, final %lld, peer now %lld final %lld, window %d (%s)\n",
            player_, (long long)when, (long long)frame, (long long)history_->oldest(),
            (long long)frame_, (long long)st_.now, (long long)Confirmed(), (long long)peer_now_,
            (long long)peer_final_, Window(), back_why_);
        return End("The link fell out of step with the other player.");
    }

    // The pins this side told of from that frame on, to tell them again
    // only if the frames run again write others.
    const int64_t from = frames_[frame].first;
    const std::map<int64_t, uint16_t> told(pins_out_.lower_bound(from), pins_out_.end());
    pins_out_.erase(pins_out_.lower_bound(from), pins_out_.end());

    replaying_ = true;
    const bool ok = history_->Rollback(frame, [&](int64_t f) {
        auto& entry = frames_[f];
        entry.first = st_.now;
        run_frame(entry.second);
        if (frame_hook_)
            frame_hook_(f);
        // What this frame has for the other side goes now: it is waiting
        // for it, and the frames still to run again take a while.
        Flush();
    });
    replaying_ = false;
    if (!ok)
        return End("The link fell out of step with the other player.");

    const int64_t depth = frame_ - frame;
    RB_TRACE("P%d back to frame %lld for %lld (%lld frames)\n", player_, (long long)frame,
        (long long)when, (long long)depth);
    stats_.rollbacks++;
    stats_.frames_replayed += depth;
    stats_.max_depth = std::max<int64_t>(stats_.max_depth, depth);

    if (told != std::map<int64_t, uint16_t>(pins_out_.lower_bound(from), pins_out_.end())) {
        out_.push_back(kMsgPinsVoid);
        PutLE<int64_t>(out_, from);
        for (auto it = pins_out_.lower_bound(from); it != pins_out_.end(); ++it)
            SendPins(it->first, it->second);
    }

    if (player_ == 0) {
        // What was sent and is not in the history any more.
        bool void_any = false;
        for (auto it = mx_.lower_bound(st_.next); it != mx_.end(); ++it) {
            if (it->second.sent) {
                it->second.sent = false;
                void_any = true;
            }
        }
        if (void_any) {
            out_.push_back(kMsgTruncate);
            PutLE<uint32_t>(out_, st_.next);
        }
    }
    return Flush();
}

void LinkRollback::Prune()
{
    const int64_t oldest = history_->oldest();
    while (!frames_.empty() && frames_.begin()->first < oldest)
        frames_.erase(frames_.begin());
    if (frames_.empty())
        return;
    const int64_t from = frames_.begin()->second.first;
    // The pins before the oldest frame, but for the last, which holds.
    for (auto* pins : { &pins_out_, &pins_in_ }) {
        auto last = pins->upper_bound(from);
        if (last != pins->begin())
            pins->erase(pins->begin(), std::prev(last));
    }
    if (player_ == 0) {
        while (!mx_.empty()) {
            auto it = mx_.begin();
            const MasterTransfer& t = it->second;
            if (!(t.started && t.used && t.end < from))
                break;
            if (t.replied)
                last_reply_ = t.reply_word;
            pruned_start_ = t.start;
            pruned_pos_ = t.pos;
            if (TraceLevel() == 2) {
                const bool confirmed = t.replied && t.reply_chain == t.key && t.reply_word == t.used_word;
                fprintf(stderr, "final #%u %lld %04x %04x%s\n", it->first, (long long)t.start, t.word,
                    t.used_word, confirmed ? "" : " UNCONFIRMED");
            }
            mx_.erase(it);
        }
    } else {
        while (!sx_.empty()) {
            auto it = sx_.begin();
            if (it->first >= st_.next || it->second.start + kTransferTicks[0] >= from)
                break;
            if (TraceLevel() == 2)
                fprintf(stderr, "final #%u %lld %04x %04x%s\n", it->first, (long long)it->second.start,
                    it->second.word, it->second.reply_word,
                    it->second.start + kTransferTicks[0] < std::min(st_.now, peer_final_) ? "" : " UNCONFIRMED");
            sx_.erase(it);
        }
    }
}

bool LinkRollback::Frame(GBA& gba, int ticks, const std::function<void(int)>& run_frame)
{
    const uint32_t called = WallMs();
    if (returned_ms_)
        idle_ms_ += (std::min((double)(called - returned_ms_) + sound_ms_, 100.0) - idle_ms_) * 0.05;
    const double sound = gba.emuSoundWaitMs;
    const bool ok = FrameBody(gba, ticks, run_frame);
    sound_ms_ = gba.emuSoundWaitMs - sound;
    returned_ms_ = WallMs();
    return ok;
}

void LinkRollback::Idle(GBA& gba, int ms, const std::function<void(int)>& run_frame)
{
    sf::Clock spent;
    for (;;) {
        const int left = ms - spent.getElapsedTime().asMilliseconds();
        if (left <= 0)
            return;
        if (ended_ || !history_) {
            sf::sleep(sf::milliseconds(left));
            return;
        }
        const LinkStream::Result r = stream_.Fill(stream_.Buffered() + 1, left);
        if (r == LinkStream::Result::Dropped || r == LinkStream::Result::Suspended) {
            // The next frame call ends the session.
            sf::sleep(sf::milliseconds(std::max(0, ms - spent.getElapsedTime().asMilliseconds())));
            return;
        }
        if (!Receive())
            return;
        if (back_to_ != kNever && !Rollback(gba, run_frame))
            return;
        LearnFinal();
    }
}

bool LinkRollback::FrameBody(GBA& gba, int ticks, const std::function<void(int)>& run_frame)
{
    if (ended_)
        return false;
    if (TraceLevel() == 3 && WallMs() - status_at_ >= 2000) {
        status_at_ = WallMs();
        fprintf(stderr,
            "rollback P%d: frame %lld now %lld final %lld | peer now %lld final %lld | "
            "waits %lld caught up %lld back %lld | rtt %.0f window %d ahead %.1f\n",
            player_, (long long)frame_, (long long)st_.now, (long long)Confirmed(),
            (long long)peer_now_, (long long)peer_final_, (long long)stats_.waits,
            (long long)stats_.catch_ups, (long long)stats_.rollbacks, rtt_ms_, Window(), stats_.ahead);
    }
    if (!history_) {
        history_ = std::make_unique<RollbackHistory>(gba, kHistoryFrames,
            [this](std::vector<uint8_t>& out) { SaveState(out); },
            [this](const std::vector<uint8_t>& in) { LoadState(in); });
    }

    if (!Receive())
        return false;
    if (back_to_ != kNever && !Rollback(gba, run_frame))
        return false;

    LearnFinal();

    // Too far past the final history, or past the other side: wait for it.
    // The master's history is final while the games make no transfers,
    // however far behind the slave is, and a master that ran on past a
    // paused slave stood still at the next transfer until the slave had
    // run all that time (two thirds of the pause).
    sf::Clock waited;
    bool waiting = false;
    while (st_.now - std::min(Confirmed(), peer_now_) > (int64_t)Window() * kFrameTicks) {
        if (!waiting) {
            waiting = true;
            stats_.waits++;
            if (TraceLevel() == 3 || TraceLevel() == 1)
                TraceWait();
            held_up_ = QuietMs() >= kQuietMs;
            if (!held_up_ || WallMs() - quiet_sent_ >= kQuietSendMs) {
                quiet_sent_ = WallMs();
                SendHorizon();
                if (!Flush())
                    return false;
            }
        }
        stats_.unconfirmed = (double)(st_.now - Confirmed()) / kFrameTicks;
        stats_.final_frames = FinalFrames();
        const int ms = waited.getElapsedTime().asMilliseconds();
        if (ms >= kWaitMs) {
            stats_.wait_ms += ms;
            return true;
        }
        const LinkStream::Result r = stream_.Fill(stream_.Buffered() + 1, 2);
        if (r == LinkStream::Result::Dropped || r == LinkStream::Result::Suspended)
            return End("The other player disconnected.");
        if (!Receive())
            return false;
        if (back_to_ != kNever && !Rollback(gba, run_frame))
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
    bool catch_up = false;
    // The other side's time as it last said, plus the way here: not run on
    // by the clock since, which would take it for running at the
    // console's rate (two unthrottled sides are not).
    if (peer_wall_rx_ && rtt_ms_ > 0 && idle_ms_ >= kPacedIdleMs) {
        const double peer = (double)peer_now_ + rtt_ms_ / 2 * kTicksPerMs;
        // The slave is to trail the master by the way there and a little:
        // a transfer then reaches it before its game is at the transfer's
        // time, and it runs it as it comes. Level with the master it ran
        // every transfer's time before the transfer came, and went back
        // for each (three frames run again for every frame at 40 ms one
        // way, eight at 150). The master guesses the slave's words that
        // much further ahead instead, and goes back that much further for
        // a wrong one, but only for those. Neither player's buttons wait:
        // each game takes its own at its own time. Not where the window is
        // at its longest already (a round trip past 220 ms): the master's
        // final history is that much older too, and it would wait more
        // (a tenth to a third more, measured at 300 to 400 ms).
        const double room = std::max(0.0, std::min(1.0, (kMaxWindow - Window()) / 8.0));
        const double lag = (rtt_ms_ / 2 / kFrameMs + kSlaveLagFrames) * room;
        const double ahead = ((double)st_.now - peer) / kFrameTicks + (player_ == 0 ? -lag : lag);
        stats_.ahead = ahead;
        if (ahead < -kCatchUpFrames && frame_ >= next_skip_) {
            // Far behind, faster.
            next_skip_ = frame_ + (ahead < -4 * kCatchUpFrames ? 2 : 8);
            catch_up = true;
        }
    }
    if (!CheckReplay(gba, run_frame))
        return false;
    if (catch_up) {
        stats_.catch_ups++;
        if (!RunFrame(gba, ticks, true, run_frame))
            return false;
    }
    return RunFrame(gba, ticks, false, run_frame);
}

// VBAM_ROLLBACK_CHECK=K: every K frames, where nothing waits to be
// corrected, goes back K frames and runs them again, and ends the link
// unless the game is then exactly where it was. Whatever a frame run again
// does not find as it was the first time (state a snapshot leaves out, a
// read that is not recorded) shows here, at the frame it happens in.
bool LinkRollback::CheckReplay(GBA& gba, const std::function<void(int)>& run_frame)
{
    static const int every = getenv("VBAM_ROLLBACK_CHECK") ? atoi(getenv("VBAM_ROLLBACK_CHECK")) : 0;
    // Not the first frames: a frontend still sets its game up in them.
    if (every <= 0 || frame_ < 120 || frame_ % every || frame_ - history_->oldest() <= every || back_to_ != kNever
        || st_.busy)
        return true;
    const int64_t from = frames_[frame_ - every].first;
    if (player_ == 0) {
        // Only with every word of those frames known and as it was used:
        // another would rightly give another state.
        for (const auto& entry : mx_) {
            const MasterTransfer& t = entry.second;
            if (t.end >= from
                && !(t.started && t.used && t.replied && t.reply_chain == t.key && t.used_word == t.reply_word))
                return true;
        }
    }
    std::vector<uint8_t> before, after;
    if (!gba.emuSnapshot(before))
        return true;
    const State link_before = st_;
    GoBack(from + 1, "the check"); // to the frame that starts then
    if (!Rollback(gba, run_frame))
        return false;
    if (!gba.emuSnapshot(after))
        return true;
    size_t first = 0, differ = before.size() != after.size() ? 1 : 0;
    for (size_t i = 0; i < before.size() && i < after.size(); i++) {
        if (before[i] != after[i] && !differ++)
            first = i;
    }
    if (!differ && !memcmp(&link_before, &st_, sizeof st_))
        return true;
    fprintf(stderr,
        "rollback P%d: frame %lld, the %d frames before it run again: %zu bytes of the state differ, the first "
        "at %zu of %zu; the link at %lld was at %lld\n",
        player_, (long long)frame_, every, differ, first, before.size(), (long long)st_.now,
        (long long)link_before.now);
    return End("A frame run again did not come out as it had.");
}

bool LinkRollback::RunFrame(GBA& gba, int ticks, bool silent, const std::function<void(int)>& run_frame)
{
    frames_[frame_] = { st_.now, ticks };
    if (!history_->BeginFrame(frame_))
        return End("The link cannot keep this game's state.");
    gba.emuSilent = silent;
    run_frame(ticks);
    gba.emuSilent = false;
    if (frame_hook_)
        frame_hook_(frame_);
    frame_++;
    stats_.frames++;
    stats_.rtt_ms = rtt_ms_;
    stats_.window = Window();
    stats_.unconfirmed = (double)(st_.now - Confirmed()) / kFrameTicks;
    stats_.final_frames = FinalFrames();

    SendHorizon();
    if (!Flush())
        return false;
    Prune();
    return true;
}
