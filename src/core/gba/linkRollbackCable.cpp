#include "core/gba/internal/linkRollbackCable.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>

#include "core/base/port.h"
#include "core/gba/gba.h"
#include "core/gba/internal/linkNormal.h"

namespace {

// A transfer's length at each of the four speeds, by the number of slaves
// (gbaLink.cpp's trtimeend).
constexpr int64_t kTransferTicks[3][4] = {
    { 72527, 18132, 12088, 6044 },
    { 106608, 26652, 17768, 8884 },
    { 133692, 33423, 22282, 11141 },
};
constexpr int64_t kLongestTransfer = kTransferTicks[2][0];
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

// The messages: a type byte, then fixed fields, little-endian.
enum : uint8_t {
    kMsgTransfer = 'T', // master: u32 index, i64 start, u16 word, u8 speed
    kMsgNormal = 'N',   // master: u32 index, i64 start, u32 word, u8 link_normal::Mode()
    kMsgTruncate = 'X', // master: u32 index: transfers from it on are void
    kMsgReply = 'R',    // slave: u32 index, u16 word, u64 ReplyKey, i64 start
    kMsgWords = 'W',    // master: u32 index, 3 x u16: the slaves' words in it
    kMsgPins = 'P',     // u8 player, i64 time, u16 RCNT: its game wrote it then
    kMsgPinsVoid = 'Q', // u8 player, i64 time: its pins for then and later are void
};

// The hash of the transfers up to one, both sides alike.
uint64_t Mix(uint64_t h, int64_t start, uint32_t word, uint8_t speed)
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
// sides' RCNT drive them (pulled up where none does): gbaLink.cpp's
// GpMergeInputs().
uint16_t MergePins(uint16_t mine, const std::vector<uint16_t>& peers)
{
    for (int pin = 0; pin < 4; pin++) {
        if (mine & (1 << (pin + 4)))
            continue; // an output reads its own latch
        int level = 1;
        for (uint16_t peer : peers)
            if ((peer >> 14) == 2 && (peer & (1 << (kPeerPin[pin] + 4))))
                level &= (peer >> kPeerPin[pin]) & 1;
        mine = (uint16_t)((mine & ~(1 << pin)) | (level << pin));
    }
    return mine;
}

}  // namespace

LinkRollbackCable::LinkRollbackCable(int player, int players, const std::vector<LinkStream*>& streams)
    : LinkRollback(player, players, streams)
{
    for (uint64_t& chain : st_.chain)
        chain = kChainStart;
    pruned_words_.fill(0xffff);
}

LinkRollbackCable::~LinkRollbackCable() = default;

int LinkRollbackCable::MessageSize(const uint8_t* msg, size_t have) const
{
    (void)have;
    switch (msg[0]) {
    case kMsgTransfer:
        return 16;
    case kMsgNormal:
        return 18;
    case kMsgTruncate:
        return 5;
    case kMsgReply:
        return 23;
    case kMsgWords:
        return 11;
    case kMsgPins:
        return 12;
    case kMsgPinsVoid:
        return 10;
    }
    return -1;
}

void LinkRollbackCable::SaveState(std::vector<uint8_t>& out) const
{
    out.resize(sizeof st_);
    memcpy(out.data(), &st_, sizeof st_);
}

void LinkRollbackCable::LoadState(const std::vector<uint8_t>& in)
{
    if (in.size() == sizeof st_)
        memcpy(&st_, in.data(), sizeof st_);
    if (player_ != 0) {
        for (auto it = sx_.lower_bound(st_.next); it != sx_.end(); ++it)
            it->second.used = false;
        return;
    }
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

void LinkRollbackCable::Start(GBA& gba, uint16_t value)
{
    const uint16_t rcnt = Reg(gba, COMM_RCNT);
    if ((rcnt & 0x8000) || (value & 0x3000) != 0x2000) {
        const bool starts = player_ == 0 && link_normal::Starts(value, Reg(gba, COMM_SIOCNT), rcnt);
        // The master's own side is as without a cable (as the socket cable).
        gba.SioStandaloneSiocntWrite(value);
        if (starts)
            BeginNormal(gba, value);
        return;
    }
    // A normal mode transfer that the game did not wait for.
    if (player_ == 0 && st_.busy && (st_.cur_speed & kNormal))
        CompleteNormal(gba);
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

void LinkRollbackCable::BeginTransfer(GBA& gba, uint16_t siocnt)
{
    const uint32_t n = st_.next++;
    const uint16_t word = Reg(gba, COMM_SIODATA8);
    const uint8_t speed = siocnt & 3;
    // On the grid: see kStartGrid.
    const int64_t start = (st_.now + kStartGrid - 1) / kStartGrid * kStartGrid;

    MasterTransfer& t = mx_[n];
    t.start = start;
    t.end = start + kTransferTicks[players_ - 2][speed];
    t.word = word;
    t.speed = speed;
    t.started = true;
    t.used = false;
    for (int s = 1; s < players_; s++) {
        Answer& a = t.slave[s];
        a.key = ReplyKey(st_.chain[s], start, speed);
        st_.chain[s] = Mix(st_.chain[s], start, word, speed);
        // The slave's newest answer is to this history: it does not send it
        // again. Its answer is the one to the history it has, and it has
        // this one: it was told of it before, answered, and what it was
        // told since came to the same. Where the answer came while another,
        // to the history this side then had, was held, it was not taken;
        // the master then waited here for an answer the slave had already
        // given, for good.
        if (!a.known() && a.last_replied && a.last_key == a.key) {
            a.replied = true;
            a.reply_word = a.last_word;
            a.reply_key = a.key;
        }
    }
    {
        // Its place in the burst: games send a packet a frame, a word a
        // transfer, and what a slave sends depends on the place.
        auto it = mx_.find(n - 1);
        t.step = LinkGuess::Next(n > 0 && it != mx_.end() ? it->second.step : pruned_step_, start, word);
    }
    if (!t.sent || t.sent_start != t.start || t.sent_word != word || t.sent_speed != speed)
        SendTransfer(n, t);
    RB_TRACE("P%d start #%u at %lld word %04x speed %d%s wall %u\n", player_, n, (long long)t.start,
        word, speed, replaying() ? " (again)" : "", WallMs());
    if (!replaying()) {
        stats_.transfers++;
        Flush();
    }

    st_.busy = true;
    st_.cur = n;
    st_.cur_start = t.start;
    st_.cur_end = t.end;
    st_.cur_master = word;
    st_.cur_speed = speed;
    SetReg(gba, COMM_SIOMULTI0, word);
    SetReg(gba, COMM_SIOMULTI1, 0xffff);
    SetReg(gba, COMM_SIOMULTI2, 0xffff);
    SetReg(gba, COMM_SIOMULTI3, 0xffff);
}

void LinkRollbackCable::BeginNormal(GBA& gba, uint16_t siocnt)
{
    if (st_.busy)
        CompleteTransfer(gba);
    const uint32_t n = st_.next++;
    const uint8_t mode = link_normal::Mode(siocnt);
    const uint32_t word = gba.CPUNormalWord((mode & link_normal::k32Bits) != 0);
    MasterTransfer& t = mx_[n];
    t.start = st_.now;
    t.end = t.start + link_normal::Ticks(mode);
    t.word = word;
    t.speed = kNormal | mode;
    t.started = true;
    t.used = false;
    for (int s = 1; s < players_; s++)
        st_.chain[s] = Mix(st_.chain[s], t.start, word, t.speed);
    // Not a step of the multiplayer transfers, whose guesses go on from the last.
    auto it = mx_.find(n - 1);
    t.step = n > 0 && it != mx_.end() ? it->second.step : pruned_step_;
    if (!t.sent || t.sent_start != t.start || t.sent_word != word || t.sent_speed != t.speed)
        SendTransfer(n, t);
    if (!replaying())
        stats_.transfers++;
    st_.busy = true;
    st_.cur = n;
    st_.cur_start = t.start;
    st_.cur_end = t.end;
    st_.cur_master = word;
    st_.cur_speed = t.speed;
}

void LinkRollbackCable::CompleteNormal(GBA& gba)
{
    st_.busy = false;
    if (player_ == 0) {
        mx_[st_.cur].used = true;
        return;
    }
    st_.next++;
    const uint32_t word = link_normal::Word(player_, st_.cur_master, st_.passed);
    st_.passed[1] = st_.passed[0];
    st_.passed[0] = st_.cur_master;
    gba.CPUTakeNormalWord(word, (st_.cur_speed & link_normal::k32Bits) != 0);
}

uint16_t LinkRollbackCable::Guess(int slave, uint32_t n)
{
    // The transfers since the final history, as this one has them.
    std::vector<LinkGuess::Step> pending;
    for (auto it = mx_.lower_bound(learned_); it != mx_.end() && it->first < n; ++it) {
        if (it->second.speed & kNormal)
            continue;
        const Answer& a = it->second.slave[slave];
        LinkGuess::Step step = it->second.step;
        step.theirs = a.known() ? a.reply_word : it->second.used ? a.used_word : a.reply_word;
        step.replied = a.replied;
        step.reply = a.reply_word;
        pending.push_back(step);
    }
    MasterTransfer& t = mx_[n];
    Answer& a = t.slave[slave];
    return guess_[slave].Guess(pending, t.step, &a.votes, Hinted(t, slave) ? &a.hint_word : nullptr);
}

void LinkRollbackCable::CompleteTransfer(GBA& gba)
{
    if (st_.cur_speed & kNormal) {
        CompleteNormal(gba);
        return;
    }
    std::array<uint16_t, kMaxPlayers> words;
    words.fill(0xffff);
    words[0] = (uint16_t)st_.cur_master;
    if (player_ == 0) {
        MasterTransfer& t = mx_[st_.cur];
        for (int s = 1; s < players_; s++) {
            Answer& a = t.slave[s];
            a.used_word = words[s] = a.known() ? a.reply_word : Guess(s, st_.cur);
            RB_TRACE("P0 complete #%u at %lld slave %d %04x (%s)\n", st_.cur, (long long)st_.now, s,
                words[s], a.known() ? "known" : "guessed");
        }
        t.used = true;
        SendWords(st_.cur, t);
    } else {
        st_.next++;
        words[player_] = st_.cur_slave;
        if (players_ > 2) {
            SlaveTransfer& t = sx_[st_.cur];
            for (int s = 1; s < players_; s++) {
                if (s == player_)
                    continue;
                if (t.told) {
                    words[s] = t.words[s];
                } else {
                    // As in the transfer before.
                    auto it = sx_.find(st_.cur - 1);
                    words[s] = st_.cur && it != sx_.end() ? it->second.used_words[s] : pruned_words_[s];
                }
            }
            t.used = true;
            t.used_words = words;
        }
    }
    // The others' words are part of what each slave has seen.
    if (players_ > 2) {
        for (int p = 1; p < players_; p++) {
            for (int s = 1; s < players_; s++)
                if (s != p && (player_ == 0 || player_ == p))
                    st_.chain[p] = Mix(st_.chain[p], s, words[s], 0x40);
        }
    }
    st_.busy = false;
    if (player_ && st_.cur_absent)
        return;
    if (Reg(gba, COMM_SIOCNT) & 0x4000)
        gba.CPURaiseSioIRQ();
    SetReg(gba, COMM_SIOCNT, (uint16_t)((Reg(gba, COMM_SIOCNT) & 0xff0f) | (player_ << 4)));
    SetReg(gba, COMM_SIOMULTI0, words[0]);
    SetReg(gba, COMM_SIOMULTI1, words[1]);
    SetReg(gba, COMM_SIOMULTI2, words[2]);
    SetReg(gba, COMM_SIOMULTI3, words[3]);
}

void LinkRollbackCable::SendPins(int64_t when, uint16_t rcnt)
{
    std::vector<uint8_t> msg{ kMsgPins, (uint8_t)player_ };
    RollbackPut<int64_t>(msg, when);
    RollbackPut<uint16_t>(msg, rcnt);
    Post(msg);
}

void LinkRollbackCable::TellPins(uint16_t rcnt)
{
    // Entering the mode, a change in it and leaving it (as the socket
    // cable's GpSocketRcntWritten()).
    if (rcnt == st_.pins || ((rcnt >> 14) != 2 && (st_.pins >> 14) != 2))
        return;
    st_.pins = rcnt;
    pins_out_[st_.now] = rcnt;
    RB_TRACE("P%d pins %04x at %lld%s\n", player_, rcnt, (long long)st_.now, replaying() ? " (again)" : "");
    // Frames run again tell theirs once they are all run, if they differ
    // (FinishReplay()).
    if (!replaying()) {
        SendPins(st_.now, rcnt);
        Flush();
    }
}

void LinkRollbackCable::PinsWritten(GBA& gba, uint16_t rcnt)
{
    st_.pins_begun = true;
    TellPins(rcnt);
    // A read right after the write sees the other sides' pins.
    ReadPins(gba, false);
}

bool LinkRollbackCable::PeersDrivePins() const
{
    for (const auto& pins : pins_in_)
        if (!pins.empty() && (pins.rbegin()->second >> 14) == 2 && (pins.rbegin()->second & 0xf0))
            return true;
    return false;
}

void LinkRollbackCable::ReadPins(GBA& gba, bool interrupt)
{
    const uint16_t rcnt = Reg(gba, COMM_RCNT);
    in_pins_ = (rcnt >> 14) == 2;
    if (!in_pins_)
        return;
    pins_read_ = std::max(pins_read_, st_.now);
    std::vector<uint16_t> peers;
    for (const auto& pins : pins_in_) {
        auto it = pins.upper_bound(st_.now);
        if (it != pins.begin())
            peers.push_back(std::prev(it)->second);
    }
    const uint16_t merged = MergePins(rcnt, peers);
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

void LinkRollbackCable::GoBackForPins(int64_t when)
{
    // Not for a game that was not reading them then.
    if (when > st_.now || when > pins_read_)
        return;
    // Further back than the frames kept (a side that ran on alone while
    // the other's game was not driving its pins): from the oldest. The
    // pins are each game's own view of the others, not a history they
    // must agree on.
    const int64_t oldest = OldestTime();
    if (oldest != kRollbackNever && when <= oldest)
        when = oldest + 1;
    GoBack(when, "the pins");
}

void LinkRollbackCable::Update(GBA& gba, int ticks)
{
    if (!st_.pins_begun) {
        // An RCNT from before the session.
        st_.pins_begun = true;
        TellPins(Reg(gba, COMM_RCNT));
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
        if (t.speed & kNormal) {
            st_.chain[player_] = Mix(st_.chain[player_], t.start, t.word, t.speed);
            st_.busy = true;
            st_.cur = st_.next;
            st_.cur_start = t.start;
            st_.cur_end = t.start + link_normal::Ticks(t.speed);
            st_.cur_master = t.word;
            st_.cur_speed = t.speed;
            continue;
        }
        // The slave's word goes on the cable as the transfer starts. With
        // the game's port in another mode (General-Purpose at boot, or
        // between two sessions) it is off the chain: the master's transfer
        // completes all the same and reads 0xffff, and this game sees
        // nothing of it (as the socket cable's SendNotTakingPart()).
        const bool absent = (Reg(gba, COMM_RCNT) & 0x8000) || (Reg(gba, COMM_SIOCNT) & 0x3000) != 0x2000;
        const uint16_t word = absent ? 0xffff : Reg(gba, COMM_SIODATA8);
        RB_TRACE("P%d transfer #%u at %lld (now %lld) master %04x slave %04x wall %u\n", player_, st_.next,
            (long long)t.start, (long long)st_.now, t.word, word, WallMs());
        const uint64_t key = ReplyKey(st_.chain[player_], t.start, t.speed);
        st_.chain[player_] = Mix(st_.chain[player_], t.start, t.word, t.speed);
        if (!t.replied || t.reply_word != word || t.reply_key != key) {
            t.replied = true;
            t.reply_word = word;
            t.reply_key = key;
            std::vector<uint8_t> msg{ kMsgReply };
            RollbackPut<uint32_t>(msg, st_.next);
            RollbackPut<uint16_t>(msg, word);
            RollbackPut<uint64_t>(msg, key);
            RollbackPut<int64_t>(msg, t.start);
            Post(msg);
            if (!replaying())
                Flush();
        }
        st_.busy = true;
        st_.cur = st_.next;
        st_.cur_start = t.start;
        st_.cur_end = t.start + kTransferTicks[players_ - 2][t.speed & 3];
        st_.cur_master = t.word;
        st_.cur_slave = word;
        st_.cur_speed = t.speed;
        st_.cur_absent = absent;
        if (!absent) {
            SetReg(gba, COMM_SIOMULTI0, (uint16_t)t.word);
            SetReg(gba, COMM_SIOCNT, Reg(gba, COMM_SIOCNT) | 0x80);
        }
    }
}

void LinkRollbackCable::SendTransfer(uint32_t n, MasterTransfer& t)
{
    const bool normal = (t.speed & kNormal) != 0;
    std::vector<uint8_t> msg{ normal ? (uint8_t)kMsgNormal : (uint8_t)kMsgTransfer };
    RollbackPut<uint32_t>(msg, n);
    RollbackPut<int64_t>(msg, t.start);
    if (normal)
        RollbackPut<uint32_t>(msg, t.word);
    else
        RollbackPut<uint16_t>(msg, (uint16_t)t.word);
    RollbackPut<uint8_t>(msg, (uint8_t)(t.speed & ~kNormal));
    Post(msg);
    t.sent = true;
    t.sent_start = t.start;
    t.sent_word = t.word;
    t.sent_speed = t.speed;
}

// What the master completed it with, for the slaves of more than one: each
// needs the others' words, and the history is the master's.
void LinkRollbackCable::SendWords(uint32_t n, MasterTransfer& t)
{
    if (players_ <= 2)
        return;
    std::array<uint16_t, kMaxPlayers> words{};
    for (int s = 1; s < players_; s++)
        words[s] = t.slave[s].used_word;
    if (t.words_sent && t.sent_words == words)
        return;
    t.words_sent = true;
    t.sent_words = words;
    std::vector<uint8_t> msg{ kMsgWords };
    RollbackPut<uint32_t>(msg, n);
    for (int s = 1; s < kMaxPlayers; s++)
        RollbackPut<uint16_t>(msg, words[s]);
    Post(msg);
    if (!replaying())
        Flush();
}

bool LinkRollbackCable::Handle(int peer, const uint8_t* msg, size_t size)
{
    (void)size;
    const uint8_t type = *msg++;
    switch (type) {
    case kMsgReply:
        if (player_ == 0)
            return HandleReply(peers()[peer].player, msg);
        break;
    case kMsgTransfer:
    case kMsgNormal:
        if (player_)
            return HandleTransfer(msg, type == kMsgNormal);
        break;
    case kMsgTruncate:
        if (player_)
            return HandleTruncate(msg);
        break;
    case kMsgWords:
        if (player_ && players_ > 2)
            return HandleWords(msg);
        break;
    case kMsgPins:
    case kMsgPinsVoid:
        return HandlePins(peer, msg, type == kMsgPins);
    }
    return true; // not one this side is sent: left out
}

bool LinkRollbackCable::HandleTransfer(const uint8_t* msg, bool normal)
{
    const uint32_t n = RollbackGet<uint32_t>(msg);
    const int64_t start = RollbackGet<int64_t>(msg);
    const uint32_t word = normal ? RollbackGet<uint32_t>(msg) : RollbackGet<uint16_t>(msg);
    const uint8_t speed = (uint8_t)(RollbackGet<uint8_t>(msg) | (normal ? kNormal : 0));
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

bool LinkRollbackCable::HandleTruncate(const uint8_t* msg)
{
    const uint32_t n = RollbackGet<uint32_t>(msg);
    for (auto it = sx_.lower_bound(n); it != sx_.end();) {
        if (it->second.start <= st_.now)
            GoBack(it->second.start, "transfers voided");
        it = sx_.erase(it);
    }
    return true;
}

bool LinkRollbackCable::HandleWords(const uint8_t* msg)
{
    const uint32_t n = RollbackGet<uint32_t>(msg);
    std::array<uint16_t, kMaxPlayers> words{};
    for (int s = 1; s < kMaxPlayers; s++)
        words[s] = RollbackGet<uint16_t>(msg);
    auto it = sx_.find(n);
    if (it == sx_.end())
        return true; // long final, or voided since
    SlaveTransfer& t = it->second;
    t.told = true;
    t.words = words;
    if (t.used) {
        for (int s = 1; s < players_; s++) {
            if (s != player_ && t.used_words[s] != words[s]) {
                stats_.wrong_guesses++;
                GoBack(t.start + kTransferTicks[players_ - 2][t.speed & 3], "another player's word");
                break;
            }
        }
    }
    return true;
}

bool LinkRollbackCable::HandleReply(int slave, const uint8_t* msg)
{
    const uint32_t n = RollbackGet<uint32_t>(msg);
    const uint16_t word = RollbackGet<uint16_t>(msg);
    const uint64_t key = RollbackGet<uint64_t>(msg);
    const int64_t start = RollbackGet<int64_t>(msg);
    if (!mx_.empty() && n < mx_.begin()->first)
        return true; // long final
    MasterTransfer& t = mx_[n];
    Answer& a = t.slave[slave];
    RB_TRACE("P0 reply #%u from %d %04x %s wall %u\n", n, slave, word, key == a.key ? "valid" : "other",
        WallMs());
    // An answer to this history stays: the slave's word for it is
    // what it is, whatever history the slave has gone on to since (one
    // this side has left again, with its answers still on their way).
    // Taking the later answer for it made the transfer unconfirmed
    // again, behind where the slave had been told the history was
    // final.
    const bool known = t.started && a.known();
    a.last_replied = true;
    a.last_word = word;
    a.last_key = key;
    if (key == a.key || !known) {
        a.replied = true;
        a.reply_word = word;
        a.reply_key = key;
    }
    if (key != a.key) {
        // An answer to another history: a guess, where that has done
        // better than the others.
        a.hinted = true;
        a.hint_word = word;
        a.hint_start = start;
        if (!known && t.started && t.used && Guess(slave, n) != a.used_word) {
            stats_.hints++;
            GoBack(t.end, "a hint");
        }
    }
    // An answer to the history as it ran, and not the word guessed.
    if (t.used && key == a.key && word != a.used_word) {
        stats_.wrong_guesses++;
        if (RollbackTraceLevel() == 4)
            fprintf(stderr, "wrong #%u at %+.1f: master %04x guessed %04x slave %04x%s\n", n,
                (double)(t.start - st_.now) / kRollbackFrameTicks, t.word, a.used_word, word,
                a.reguessed ? " (again)" : "");
        a.reguessed = true;
        GoBack(t.end, "a wrong guess");
    }
    return true;
}

bool LinkRollbackCable::HandlePins(int peer, const uint8_t* msg, bool set)
{
    const uint8_t* const whole = msg - 1;
    int player = RollbackGet<uint8_t>(msg);
    if (player_ == 0)
        player = peers()[peer].player;
    if (player == player_ || player >= players_)
        return true;
    std::map<int64_t, uint16_t>& pins = pins_in_[player];
    const int64_t when = RollbackGet<int64_t>(msg);
    if (set) {
        const uint16_t rcnt = RollbackGet<uint16_t>(msg);
        pins[when] = rcnt;
        RB_TRACE("P%d pins of P%d %04x at %lld (now %lld)\n", player_, player, rcnt, (long long)when,
            (long long)st_.now);
        GoBackForPins(when);
    } else {
        auto it = pins.lower_bound(when);
        if (it != pins.end()) {
            GoBackForPins(it->first);
            pins.erase(it, pins.end());
        }
    }
    // The clients hear of each other from the server.
    if (player_ == 0 && players_ > 2) {
        std::vector<uint8_t> out(whole, msg);
        out[1] = (uint8_t)player;
        Post(out, peer);
    }
    return true;
}

bool LinkRollbackCable::Confirmed(const MasterTransfer& t) const
{
    if (!t.started || !t.used)
        return false;
    if (t.speed & kNormal)
        return true;
    for (int s = 1; s < players_; s++)
        if (!t.slave[s].known() || t.slave[s].reply_word != t.slave[s].used_word)
            return false;
    return true;
}

// Learns from the transfers that have become final, and scores how the
// guesses would have done on them. Not from every answer as it comes: an
// answer to a history that had a wrong guess in it (the master's words
// after it were not what they came to be) taught the table that history's
// words, and it guessed them again.
void LinkRollbackCable::LearnFinal()
{
    if (player_ != 0)
        return;
    for (auto it = mx_.lower_bound(learned_); it != mx_.end(); ++it) {
        if (!Confirmed(it->second))
            break;
        for (int s = 1; s < players_ && !(it->second.speed & kNormal); s++) {
            LinkGuess::Step step = it->second.step;
            step.theirs = it->second.slave[s].reply_word;
            guess_[s].Final(step, &it->second.slave[s].votes);
        }
        learned_ = it->first + 1;
    }
}

int64_t LinkRollbackCable::Confirmed() const
{
    if (player_ != 0)
        return std::min(st_.now, peers()[0].final);
    // Reading pins another side's game drives, this side's history is
    // final as far as the others have run: what they write to them next
    // has a later time.
    const int64_t now = in_pins_ && PeersDrivePins() ? std::min(st_.now, PeersNow()) : st_.now;
    for (const auto& each : mx_) {
        const auto& t = each.second;
        if (!t.started)
            break;
        if (!t.used)
            continue; // in progress
        if (!Confirmed(t))
            return std::min(t.end, now);
    }
    return now;
}

void LinkRollbackCable::DescribeWait() const
{
    if (player_ != 0)
        return;
    for (const auto& each : mx_) {
        const uint32_t n = each.first;
        const auto& t = each.second;
        if (!t.started || !t.used || Confirmed(t))
            continue;
        for (int s = 1; s < players_; s++) {
            const Answer& a = t.slave[s];
            if (!a.known() || a.reply_word != a.used_word)
                fprintf(stderr, " | #%u at %+.1f, P%d: %s", n, (double)(t.start - st_.now) / kRollbackFrameTicks,
                    s, !a.replied ? "no reply" : !a.known() ? "reply to another history" : "guessed wrong");
        }
        break;
    }
}

bool LinkRollbackCable::Settled(int64_t from) const
{
    if (st_.busy)
        return false;
    for (const auto& entry : mx_)
        if (entry.second.end >= from && !Confirmed(entry.second))
            return false;
    for (const auto& entry : sx_)
        if (players_ > 2 && entry.second.used && (!entry.second.told || entry.second.words != entry.second.used_words))
            return false;
    return true;
}

void LinkRollbackCable::BeginReplay(int64_t from)
{
    // The pins this side told of from that frame on, to tell them again
    // only if the frames run again write others.
    const auto it = pins_out_.lower_bound(from);
    pins_told_ = std::map<int64_t, uint16_t>(it, pins_out_.end());
    pins_out_.erase(it, pins_out_.end());
}

void LinkRollbackCable::FinishReplay(int64_t from)
{
    if (pins_told_ != std::map<int64_t, uint16_t>(pins_out_.lower_bound(from), pins_out_.end())) {
        std::vector<uint8_t> msg{ kMsgPinsVoid, (uint8_t)player_ };
        RollbackPut<int64_t>(msg, from);
        Post(msg);
        for (auto it = pins_out_.lower_bound(from); it != pins_out_.end(); ++it)
            SendPins(it->first, it->second);
    }
    if (player_ != 0)
        return;
    // What was sent and is not in the history any more.
    bool void_any = false;
    for (auto it = mx_.lower_bound(st_.next); it != mx_.end(); ++it) {
        it->second.words_sent = false;
        if (it->second.sent) {
            it->second.sent = false;
            void_any = true;
        }
    }
    if (void_any) {
        std::vector<uint8_t> msg{ kMsgTruncate };
        RollbackPut<uint32_t>(msg, st_.next);
        Post(msg);
    }
}

void LinkRollbackCable::Prune(int64_t from)
{
    // The pins before the oldest frame, but for the last, which holds.
    auto prune_pins = [from](std::map<int64_t, uint16_t>& pins) {
        auto last = pins.upper_bound(from);
        if (last != pins.begin())
            pins.erase(pins.begin(), std::prev(last));
    };
    prune_pins(pins_out_);
    for (auto& pins : pins_in_)
        prune_pins(pins);
    while (player_ == 0 && !mx_.empty()) {
        auto it = mx_.begin();
        const MasterTransfer& t = it->second;
        if (!(t.started && t.used && t.end < from))
            break;
        pruned_step_ = t.step;
        if (RollbackTraceLevel() == 2)
            fprintf(stderr, "final #%u %lld %04x", it->first, (long long)t.start, t.word);
        for (int s = 1; s < players_; s++) {
            if (RollbackTraceLevel() == 2)
                fprintf(stderr, " %04x", t.slave[s].used_word);
        }
        if (RollbackTraceLevel() == 2)
            fprintf(stderr, "%s\n", Confirmed(t) ? "" : " UNCONFIRMED");
        mx_.erase(it);
    }
    while (player_ != 0 && !sx_.empty()) {
        auto it = sx_.begin();
        SlaveTransfer& t = it->second;
        if (it->first >= st_.next || t.start + kLongestTransfer >= from)
            break;
        t.used_words[player_] = t.reply_word;
        if (RollbackTraceLevel() == 2) {
            fprintf(stderr, "final #%u %lld %04x", it->first, (long long)t.start, t.word);
            for (int s = 1; s < players_; s++)
                fprintf(stderr, " %04x", t.used_words[s]);
            fprintf(stderr, "%s\n",
                t.start + kLongestTransfer < std::min(st_.now, peers()[0].final) ? "" : " UNCONFIRMED");
        }
        if (!(t.speed & kNormal))
            pruned_words_ = t.used_words;
        sx_.erase(it);
    }
}
