// Button press mode's playout: the frames kept waiting while no button
// changes and let go when one does (LinkPlayout), and their sound
// (LinkPlayoutSound), with made-up arrivals; see linkPlayout.h.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <vector>

#include "core/gba/internal/linkPlayout.h"

namespace {

constexpr double kServerFrameMs = 1000.0 / 59.7275;
constexpr double kTickMs = 1000.0 / 60;

struct Played {
    int64_t repeats = 0, skipped = 0, shown = 0;
    // The age of the frame on screen, ms, at each of this side's frames.
    std::vector<double> age;
    // Frames waiting once one is shown.
    std::vector<int> waiting;
    std::vector<double> at;
};

// `seconds` of a server's frames, each held up on its way by what `delay`
// gives for its number, shown by a client that keeps up to `depth`, whose
// player changes the buttons at `presses`.
template <typename Delay>
Played Simulate(int depth, double seconds, Delay delay, const std::vector<double>& presses = {})
{
    LinkPlayout playout;
    playout.set_max_depth(depth);
    Played run;
    std::deque<double> queue; // the arrival times of the frames waiting
    double arrives = 0;
    int64_t sent = 0;
    auto next_arrival = [&] {
        // In order, as a connection brings them.
        return std::max(arrives, (double)sent * kServerFrameMs + delay(sent));
    };
    double next = next_arrival();
    size_t press = 0;
    double shown_arrival = -1;
    for (double now = 3.0; now < seconds * 1000; now += kTickMs) {
        while (next <= now) {
            playout.Arrived();
            queue.push_back(next);
            arrives = next;
            sent++;
            next = next_arrival();
        }
        while (press < presses.size() && presses[press] <= now)
            playout.Buttons(presses[press++]);
        const int take = playout.Take(now, (int)queue.size());
        for (int i = 0; i < take; i++) {
            shown_arrival = queue.front();
            queue.pop_front();
        }
        if (shown_arrival >= 0) {
            run.at.push_back(now);
            run.age.push_back(now - shown_arrival);
            run.waiting.push_back((int)queue.size());
        }
    }
    run.repeats = playout.repeats();
    run.skipped = playout.skipped();
    run.shown = playout.shown();
    return run;
}

double Even(int64_t) { return 40; }

// A path that holds everything for 50 ms twice a second, and then lets
// the frames it held go at once.
double Stalls(int64_t frame)
{
    const double at = (double)frame * kServerFrameMs;
    const double in_period = std::fmod(at, 500.0);
    return 40 + (in_period < 50 ? 50 - in_period : 0);
}

double MeanAge(const Played& run, double from_ms, double to_ms)
{
    double sum = 0;
    int n = 0;
    for (size_t i = 0; i < run.at.size(); i++) {
        if (run.at[i] >= from_ms && run.at[i] < to_ms) {
            sum += run.age[i];
            n++;
        }
    }
    return n ? sum / n : 0;
}

}  // namespace

// On an even path nothing is kept: the buffer costs nothing where it is not
// needed.
TEST(LinkPlayout, KeepsNothingOnAnEvenPath)
{
    const Played plain = Simulate(0, 20, Even);
    const Played kept = Simulate(4, 20, Even);
    EXPECT_EQ(kept.skipped, plain.skipped);
    EXPECT_EQ(kept.repeats, plain.repeats);
    // This side's frames are a little shorter than the server's: now and
    // then it has none to show. Nothing else.
    EXPECT_LE(kept.repeats, 8);
    EXPECT_LT(MeanAge(kept, 2000, 20000), 2 * kTickMs);
}

// On an uneven one the frames kept take the stalls: far fewer pictures
// shown twice and frames skipped.
TEST(LinkPlayout, EvensOutAnUnevenPath)
{
    const Played plain = Simulate(0, 20, Stalls);
    const Played kept = Simulate(4, 20, Stalls);
    // Shown as they come: every stall shows pictures again and skips the
    // bunch after it.
    EXPECT_GT(plain.repeats, 60);
    EXPECT_GT(plain.skipped, 30);
    EXPECT_LT(kept.repeats, plain.repeats / 4);
    EXPECT_LT(kept.skipped, 6);
}

// A press lets go of the frames kept: its answer is on the screen as soon
// as with nothing kept, and the frames are kept again once the buttons
// rest.
TEST(LinkPlayout, LetsGoWhenAButtonChanges)
{
    const std::vector<double> presses = { 10000, 10100 };
    const Played kept = Simulate(4, 20, Stalls, presses);
    const Played plain = Simulate(0, 20, Stalls, presses);
    const Played idle = Simulate(4, 20, Stalls);

    // Before it, frames were waiting.
    EXPECT_GT(MeanAge(kept, 8000, 10000), MeanAge(plain, 8000, 10000) + kTickMs);
    // From the press on, no more than with nothing kept: the picture is
    // as new as it is then.
    EXPECT_LE(MeanAge(kept, 10020, 10700), MeanAge(plain, 10020, 10700) + 1);
    for (size_t i = 0; i < kept.at.size(); i++) {
        if (kept.at[i] >= 10020 && kept.at[i] < 10700) {
            EXPECT_LE(kept.waiting[i], 1) << "at " << kept.at[i];
        }
    }
    // The frames let go are skipped once; while the buttons are busy the
    // stalls' bunches are, as with nothing kept.
    EXPECT_LE(kept.skipped - idle.skipped, 10);
    EXPECT_LT(kept.skipped, plain.skipped / 4);
    // And kept again afterwards.
    EXPECT_GT(MeanAge(kept, 13000, 20000), MeanAge(plain, 13000, 20000) + kTickMs);
}

// The option's limit holds.
TEST(LinkPlayout, KeepsNoMoreThanAsked)
{
    auto long_stalls = [](int64_t frame) {
        const double in_period = std::fmod((double)frame * kServerFrameMs, 1000.0);
        return 40 + (in_period < 200 ? 200 - in_period : 0);
    };
    const Played kept = Simulate(2, 20, long_stalls);
    for (int waiting : kept.waiting)
        EXPECT_LE(waiting, 3);
}

namespace {

constexpr int kRate = 44100;
constexpr size_t kChunkPairs = kRate / 60;

// A frame's worth of a 440 Hz tone, as the server would send it.
struct Tone {
    int64_t n = 0;
    double carry = 0;
    std::vector<uint8_t> Frame()
    {
        carry += kRate / 59.7275;
        const size_t pairs = (size_t)carry;
        carry -= (double)pairs;
        std::vector<uint8_t> bytes;
        for (size_t i = 0; i < pairs; i++, n++) {
            const int16_t v = (int16_t)std::lround(8000 * std::sin(2 * 3.14159265358979 * 440 * (double)n / kRate));
            for (int c = 0; c < 2; c++) {
                bytes.push_back((uint8_t)(v & 0xff));
                bytes.push_back((uint8_t)((v >> 8) & 0xff));
            }
        }
        return bytes;
    }
};

// The biggest step between two samples of the tone, bent by the most.
const double kMaxStep = 8000 * 2 * 3.14159265358979 * 440 / kRate * (1 + LinkPlayoutSound::kMaxBend) + 2;

double BiggestStep(const std::vector<uint16_t>& out, int16_t* last, bool* have_last)
{
    double biggest = 0;
    for (size_t i = 0; i < out.size(); i += 2) {
        const int16_t v = (int16_t)out[i];
        if (*have_last)
            biggest = std::max(biggest, std::fabs((double)v - (double)*last));
        *last = v;
        *have_last = true;
    }
    return biggest;
}

}  // namespace

// The server's frames are a little longer than this side's: the sound
// keeps up without piling up, and without a break in it.
TEST(LinkPlayoutSound, KeepsUpWithTheServer)
{
    LinkPlayoutSound sound;
    Tone tone;
    std::vector<uint16_t> out(2 * kChunkPairs);
    int16_t last = 0;
    bool have_last = false;
    double biggest = 0;
    int taken = 0;
    double server = 0;
    for (int tick = 0; tick < 3600; tick++) {
        // The server's frames that came during this one of ours.
        for (server += kTickMs; server >= kServerFrameMs; server -= kServerFrameMs) {
            const std::vector<uint8_t> frame = tone.Frame();
            sound.Add(frame.data(), frame.size());
        }
        if (sound.Take(out.data(), kChunkPairs, 0)) {
            taken++;
            biggest = std::max(biggest, BiggestStep(out, &last, &have_last));
        }
        EXPECT_LT(sound.waiting(), 3 * kChunkPairs);
    }
    // All but the frames the server did not send.
    EXPECT_GT(taken, 3600 - 30);
    EXPECT_LE(biggest, kMaxStep);
    EXPECT_EQ(sound.dropped(), 0);
}

// Frames of picture skipped leave their sound waiting: it is played a
// little faster until it is with the picture again, not cut.
TEST(LinkPlayoutSound, CatchesUpWithoutABreak)
{
    LinkPlayoutSound sound;
    Tone tone;
    std::vector<uint16_t> out(2 * kChunkPairs);
    int16_t last = 0;
    bool have_last = false;
    double biggest = 0;
    // Five frames kept, then let go.
    for (int i = 0; i < 6; i++) {
        const std::vector<uint8_t> frame = tone.Frame();
        sound.Add(frame.data(), frame.size());
    }
    int ticks = 0;
    for (; ticks < 600; ticks++) {
        const std::vector<uint8_t> frame = tone.Frame();
        sound.Add(frame.data(), frame.size());
        ASSERT_TRUE(sound.Take(out.data(), kChunkPairs, 0));
        biggest = std::max(biggest, BiggestStep(out, &last, &have_last));
        if (sound.waiting() < kChunkPairs)
            break;
    }
    // Five frames at a sixteenth each, and the last of them slower.
    EXPECT_LT(ticks, 300);
    EXPECT_GT(ticks, 60);
    EXPECT_LE(biggest, kMaxStep);
    EXPECT_EQ(sound.dropped(), 0);
}

// With frames of picture waiting, as much sound waits with them.
TEST(LinkPlayoutSound, WaitsWithThePicture)
{
    LinkPlayoutSound sound;
    Tone tone;
    std::vector<uint16_t> out(2 * kChunkPairs);
    for (int tick = 0; tick < 1200; tick++) {
        const std::vector<uint8_t> frame = tone.Frame();
        sound.Add(frame.data(), frame.size());
        // Three frames in before the first is out.
        if (tick >= 3)
            (void)sound.Take(out.data(), kChunkPairs, 3);
    }
    EXPECT_GT(sound.waiting(), 2 * kChunkPairs);
    EXPECT_LT(sound.waiting(), 5 * kChunkPairs);
}

// Not enough for a frame's worth: nothing is taken, and nothing lost.
TEST(LinkPlayoutSound, TakesNothingWithoutEnough)
{
    LinkPlayoutSound sound;
    std::vector<uint16_t> out(2 * kChunkPairs);
    EXPECT_FALSE(sound.Take(out.data(), kChunkPairs, 0));
    std::vector<uint8_t> some(4 * 100, 1);
    sound.Add(some.data(), some.size());
    EXPECT_FALSE(sound.Take(out.data(), kChunkPairs, 0));
    EXPECT_EQ(sound.waiting(), 100u);
}

// A bunch past all catching up (the connection stood still for a second):
// the oldest of it goes.
TEST(LinkPlayoutSound, DropsWhatIsFarTooMuch)
{
    LinkPlayoutSound sound;
    Tone tone;
    std::vector<uint16_t> out(2 * kChunkPairs);
    for (int i = 0; i < 60; i++) {
        const std::vector<uint8_t> frame = tone.Frame();
        sound.Add(frame.data(), frame.size());
    }
    ASSERT_TRUE(sound.Take(out.data(), kChunkPairs, 0));
    EXPECT_GT(sound.dropped(), 0);
    EXPECT_LT(sound.waiting(), 3 * kChunkPairs);
}
