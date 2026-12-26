#include "core/gba/internal/gbFourPlayer.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr int64_t Micros(int64_t us)
{
    return us * GbFourPlayerAdapter::kTicksPerSecond / 1000000;
}

// A byte takes 8 bits of 15.95 us.
constexpr int64_t kByteUs = 128;
constexpr int64_t kPingGapUs = 1420;
// The shortest time from a packet to the next, to which the rate's low digit
// adds milliseconds.
constexpr int64_t kPeriodUs = 17000;
// After the last byte of a long data packet and its gap. Measured between
// 0.36 and 2.15 ms, by no known rule.
constexpr int64_t kPauseUs = 360;

constexpr uint8_t kPingHeader = 0xfe;
constexpr uint8_t kAcknowledge = 0x88;
constexpr uint8_t kAskStart = 0xaa;
constexpr uint8_t kStartMark = 0xcc;
constexpr uint8_t kRestartMark = 0xff;

constexpr int64_t GapUs(uint8_t rate)
{
    return 887 + 106 * (rate >> 4);
}

}  // namespace

bool GbFourPlayerReply::operator==(const GbFourPlayerReply& other) const
{
    return !memcmp(data, other.data, sizeof(data)) && restart == other.restart;
}

void GbFourPlayerAdapter::Reset()
{
    phase = kPing;
    connected = 0;
    rate = 0;
    size = 1;
    memset(data, 0, sizeof(data));
}

int GbFourPlayerAdapter::Bytes() const
{
    return phase == kData || phase == kRestart ? size * kPlayers : 4;
}

uint8_t GbFourPlayerAdapter::Byte(int player, int place) const
{
    switch (phase) {
    case kPing:
        return place == 0 ? kPingHeader : (uint8_t)(connected << 4 | (player + 1));
    case kStart:
        return kStartMark;
    case kData:
        return data[place / size][place % size];
    default:
        return kRestartMark;
    }
}

int64_t GbFourPlayerAdapter::ByteEnd(int place) const
{
    const int64_t gap = phase == kData || phase == kRestart ? GapUs(rate) : kPingGapUs;
    return Micros(kByteUs * (place + 1) + gap * place);
}

int64_t GbFourPlayerAdapter::Period() const
{
    const int64_t period = Micros(kPeriodUs + 1000 * (rate & 0x0f));
    if (phase == kPing || phase == kStart)
        return period;
    return std::max(period, Micros((kByteUs + GapUs(rate)) * Bytes() + kPauseUs));
}

GbFourPlayerReply GbFourPlayerAdapter::Reply(const uint8_t (&sent)[kMaxBytes]) const
{
    // A game sends its answer to a byte with the next one: what counts
    // begins with the packet's second byte.
    GbFourPlayerReply reply;
    memset(&reply, 0, sizeof(reply));
    if (phase == kPing) {
        for (int i = 0; i < 3; i++)
            reply.data[i] = sent[i + 1];
        reply.data[3] = sent[0];
    } else if (phase == kData) {
        for (int i = 0; i < size; i++)
            reply.data[i] = sent[i + 1];
        int marks = 0;
        for (int i = 1; i < Bytes() && marks < 3; i++)
            marks = sent[i] == kRestartMark ? marks + 1 : 0;
        reply.restart = marks >= 3;
    }
    return reply;
}

void GbFourPlayerAdapter::Next(const GbFourPlayerReply (&replies)[kPlayers])
{
    switch (phase) {
    case kPing: {
        bool start = false;
        uint8_t answered = 0;
        for (int i = 0; i < kPlayers; i++) {
            const uint8_t* const r = replies[i].data;
            start = start || (r[0] == kAskStart && r[1] == kAskStart && r[2] == kAskStart);
            if (r[0] != kAcknowledge || r[1] != kAcknowledge)
                continue;
            // The first player's rate and size, where they differ.
            if (!answered) {
                rate = r[2];
                if (r[3] >= 1 && r[3] <= 4)
                    size = r[3];
            }
            answered |= (uint8_t)(1 << i);
        }
        if (start)
            phase = kStart; // with those who were there before
        else
            connected = answered;
        break;
    }
    case kStart:
        phase = kData;
        memset(data, 0, sizeof(data));
        break;
    case kData:
        for (int i = 0; i < kPlayers; i++) {
            if (replies[i].restart)
                phase = kRestart;
            memcpy(data[i], replies[i].data, sizeof(data[i]));
        }
        break;
    default:
        phase = kPing;
        connected = 0;
        break;
    }
}

void GbFourPlayerPort::Reset(int64_t now)
{
    memset(this, 0, sizeof(*this));
    adapter.Reset();
    start = now;
}

int64_t GbFourPlayerPort::NextByte() const
{
    // The first byte of a packet takes as long in any.
    return NeedsReplies() ? start + adapter.Period() + Micros(kByteUs) : start + adapter.ByteEnd(place);
}

void GbFourPlayerPort::TakeReplies(const GbFourPlayerReply (&replies)[GbFourPlayerAdapter::kPlayers])
{
    GbFourPlayerAdapter next = adapter;
    next.Next(replies);
    TakeAdapter(next);
}

void GbFourPlayerPort::TakeAdapter(const GbFourPlayerAdapter& next)
{
    start += adapter.Period();
    adapter = next;
    place = 0;
    memset(sent, 0, sizeof(sent));
}

bool GbFourPlayerPort::Clock(int player, bool listening, uint8_t byte, uint8_t* received)
{
    sent[place] = listening ? byte : 0;
    *received = adapter.Byte(player, place);
    if (++place < adapter.Bytes())
        return false;
    last_end = start + adapter.ByteEnd(place - 1);
    reply = adapter.Reply(sent);
    return true;
}
