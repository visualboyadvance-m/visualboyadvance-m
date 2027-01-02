#ifndef VBAM_CORE_GBA_INTERNAL_LINKPLAYOUT_H_
#define VBAM_CORE_GBA_INTERNAL_LINKPLAYOUT_H_

// Button press mode's client shows the frames the server sends, a frame of
// its own for each. They come unevenly over a real network: bunched after
// a stall, late in between. Showing each as soon as it is there, a late one
// shows the last picture again and the bunch after it has to be skipped to
// stay close behind the server, over and over; keeping some frames waiting
// instead evens that out, and makes the player's buttons that much later.
//
// The buttons are not pressed all the time. LinkPlayout keeps as many
// frames waiting as the arrivals have been late by, while no button
// changes, and from a change on, for a while, no more than without it (one):
// the answer to a press is shown as soon as it ever was, and the picture is
// even when nothing is pressed.
// The frames kept are not waited for: a late frame, which shows the last
// picture again either way, is what puts one more in the queue.
//
// LinkPlayoutSound gives the sound of those frames to the driver a frame's
// worth a time, a little faster or slower to stay with the picture: frames
// skipped are heard quickly instead of cut out.
//
// No dependencies: link_playout_test.cpp drives both with made-up arrivals.

#include <algorithm>
#include <cmath>
#include <math.h> // lround(): newlib's libstdc++ has no std::lround
#include <cstddef>
#include <cstdint>
#include <vector>

class LinkPlayout {
public:
    // Frames kept waiting at most, whatever the option says.
    static constexpr int kDepthLimit = 8;
    // After a button changes, nothing more is kept waiting than without
    // this for this long: a press and its release, and the next press of a
    // player who is pressing.
    static constexpr double kActiveMs = 700;
    // The frames of this side's the lateness is taken over (four seconds).
    static constexpr int kWindow = 240;

    // 0: the frames are shown as they come (at most one waiting).
    void set_max_depth(int frames) { max_depth_ = std::max(0, std::min(frames, int(kDepthLimit))); }
    int max_depth() const { return max_depth_; }

    void Reset()
    {
        const int max_depth = max_depth_;
        *this = LinkPlayout();
        max_depth_ = max_depth;
    }

    // A frame came.
    void Arrived() { arrived_++; }

    // The player's buttons changed, at now_ms.
    void Buttons(double now_ms)
    {
        buttons_at_ = now_ms;
        pressed_ = true;
    }

    bool Active(double now_ms) const { return pressed_ && now_ms - buttons_at_ < kActiveMs; }

    // Frames the arrivals' lateness asks to be kept: how far the frames
    // that came fell behind this side's own, and caught up again, lately.
    // No clocks are compared: a frame that is not there when one is due
    // is late, whatever held it up.
    int Needed() const
    {
        const int64_t n = std::min<int64_t>(ticks_, kWindow);
        if (n == 0)
            return 0;
        int64_t low = balance_[0], high = balance_[0];
        for (int64_t i = 1; i < n; i++) {
            low = std::min(low, balance_[i]);
            high = std::max(high, balance_[i]);
        }
        // One of it is the two sides' frames not falling together.
        return (int)std::max<int64_t>(0, std::min<int64_t>(high - low - 1, max_depth_));
    }

    // Frames that may stay waiting once one is shown.
    int Allowed(double now_ms) const
    {
        if (max_depth_ == 0 || Active(now_ms))
            return 1;
        return Needed() + 1;
    }

    // A frame of this side's, with `queued` frames waiting: how many to
    // take. The last taken is the one to show; 0 shows the last picture
    // again.
    int Take(double now_ms, int queued)
    {
        if (started_ || queued > 0) {
            // The frames that came against the frames due, since the first.
            balance_[ticks_ % kWindow] = arrived_ - ticks_;
            ticks_++;
        }
        if (queued <= 0) {
            if (started_)
                repeats_++;
            return 0;
        }
        const int allowed = Allowed(now_ms);
        const int take = queued - 1 > allowed ? queued - allowed : 1;
        // Not what waited before the first frame was shown: the server
        // sends from the moment the client connects.
        if (started_)
            skipped_ += take - 1;
        started_ = true;
        shown_++;
        return take;
    }

    // Frames shown, pictures shown again for want of a frame, and frames
    // skipped.
    int64_t shown() const { return shown_; }
    int64_t repeats() const { return repeats_; }
    int64_t skipped() const { return skipped_; }

private:
    int max_depth_ = 0;
    int64_t arrived_ = 0;
    int64_t ticks_ = 0;
    int64_t balance_[kWindow] = {};
    double buttons_at_ = 0;
    bool pressed_ = false;
    bool started_ = false;
    int64_t shown_ = 0, repeats_ = 0, skipped_ = 0;
};

// The sound of the frames, 16-bit stereo pairs, as they come, and out a
// frame's worth at a time.
class LinkPlayoutSound {
public:
    // The most the sound is played faster or slower by.
    static constexpr double kMaxBend = 1.0 / 16;
    // The bend for a frame's worth too many or too few.
    static constexpr double kBendPerFrame = 0.02;
    // More than this many frames' worth beyond what is wanted is dropped.
    static constexpr double kDropFrames = 12;

    void Reset()
    {
        pairs_.clear();
        pos_ = 0;
    }

    // A frame's sound: `bytes` of little-endian pairs.
    void Add(const uint8_t* data, size_t bytes)
    {
        for (size_t i = 0; i + 3 < bytes; i += 4) {
            pairs_.push_back((int16_t)(data[i] | (data[i + 1] << 8)));
            pairs_.push_back((int16_t)(data[i + 2] | (data[i + 3] << 8)));
        }
    }

    // Pairs waiting.
    size_t waiting() const { return pairs_.size() / 2 - (size_t)pos_; }

    // `pairs` pairs into out (2 * pairs values), with `frames` frames of
    // picture still waiting, whose sound should be too. False, and nothing
    // taken, when there is not enough.
    bool Take(uint16_t* out, size_t pairs, int frames)
    {
        if (pairs == 0)
            return false;
        const double have = (double)waiting();
        // Past all catching up (a long stall's bunch): the oldest goes.
        const double most = ((double)frames + 1 + kDropFrames) * (double)pairs;
        if (have > most) {
            const size_t drop = (size_t)(have - ((double)frames + 2) * (double)pairs);
            pairs_.erase(pairs_.begin(), pairs_.begin() + (std::ptrdiff_t)(2 * ((size_t)pos_ + drop)));
            pos_ -= std::floor(pos_);
            dropped_ += drop;
        }
        // What stays once this frame's worth is out, against the picture.
        const double over = ((double)waiting() - (double)pairs) / (double)pairs - (double)frames;
        const double bend = std::max(-kMaxBend, std::min(kBendPerFrame * over, double(kMaxBend)));
        const double step = 1.0 + bend;
        // The last pair read is the one after the last position.
        if (pos_ + step * (double)(pairs - 1) + 1 >= (double)(pairs_.size() / 2))
            return false;
        double pos = pos_;
        for (size_t i = 0; i < pairs; i++) {
            const size_t at = (size_t)pos;
            const double f = pos - (double)at;
            for (int c = 0; c < 2; c++) {
                const double a = pairs_[2 * at + c];
                const double b = pairs_[2 * (at + 1) + c];
                out[2 * i + c] = (uint16_t)(int16_t)lround(a + (b - a) * f);
            }
            pos += step;
        }
        const size_t done = (size_t)pos;
        pairs_.erase(pairs_.begin(), pairs_.begin() + (std::ptrdiff_t)(2 * done));
        pos_ = pos - (double)done;
        return true;
    }

    int64_t dropped() const { return dropped_; }

private:
    std::vector<int16_t> pairs_;
    // Where the next pair out is read, in pairs from the front.
    double pos_ = 0;
    int64_t dropped_ = 0;
};

#endif // VBAM_CORE_GBA_INTERNAL_LINKPLAYOUT_H_
