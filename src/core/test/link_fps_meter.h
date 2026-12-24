// The frame rate a linked game keeps (--min-fps): the game runners' frames
// per second of wall time, over windows of a few seconds, from the first
// second of the run to its end. A window short of the minimum fails the
// run, as an average short of --min-avg-fps does: over a link with some
// latency a game must still run at full speed. The average is the one to ask
// near 60 of: a few guesses in a row gone wrong take a window lower.
//
// Time the runner spends outside the game's control is left out: a script's
// pause, and a side waiting for its partner's script (waitpeer), which a
// side ahead of the other does whatever the link.
#ifndef VBAM_CORE_TEST_LINK_FPS_METER_H_
#define VBAM_CORE_TEST_LINK_FPS_METER_H_

#include <chrono>
#include <cstdio>

class LinkFpsMeter {
  public:
    // Seconds of wall time in a window.
    static constexpr double kWindowSeconds = 5.0;
    // Frames run before the meter starts (loading, the first frame's work).
    static constexpr long kWarmupFrames = 60;

    void SetMinimum(double fps) { min_fps_ = fps; }
    double Minimum() const { return min_fps_; }
    void SetMinimumAverage(double fps) { min_average_ = fps; }
    double MinimumAverage() const { return min_average_; }
    bool Enabled() const { return min_fps_ > 0 || min_average_ > 0; }

    // Before every emulated frame.
    void Frame() {
        if (!Enabled())
            return;
        if (++frames_seen_ <= kWarmupFrames)
            return;
        const double now = Now();
        if (window_start_ <= 0) {
            Restart(now);
            return;
        }
        window_frames_++;
        const double ran = now - window_start_ - window_excluded_;
        if (ran >= kWindowSeconds) {
            const double fps = window_frames_ / ran;
            if (windows_ == 0 || fps < worst_)
                worst_ = fps;
            total_frames_ += window_frames_;
            total_seconds_ += ran;
            windows_++;
            Restart(now);
        }
    }

    // Around time that is not the game's (a pause, a wait for the peer).
    void ExcludeBegin() {
        if (Enabled() && window_start_ > 0)
            excluded_from_ = Now();
    }
    void ExcludeEnd() {
        if (excluded_from_ > 0) {
            window_excluded_ += Now() - excluded_from_;
            excluded_from_ = 0;
        }
    }

    // At the end of the run: prints the rates; false when a window fell
    // short of the minimum, or none was measured.
    bool Report(int player) const {
        if (!Enabled())
            return true;
        if (windows_ == 0) {
            fprintf(stderr, "[P%d] fps: no %.0f s window was measured\n",
                player, kWindowSeconds);
            return false;
        }
        const double average = total_frames_ / total_seconds_;
        fprintf(stderr,
            "[P%d] fps: lowest %.1f over %d windows of %.0f s, average %.1f "
            "(minimum %.1f, average %.1f)\n",
            player, worst_, windows_, kWindowSeconds, average, min_fps_, min_average_);
        return worst_ >= min_fps_ && average >= min_average_;
    }

  private:
    static double Now() {
        return std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void Restart(double now) {
        window_start_ = now;
        window_frames_ = 0;
        window_excluded_ = 0;
    }

    double min_fps_ = 0;
    double min_average_ = 0;
    long frames_seen_ = 0;
    double window_start_ = 0;
    long window_frames_ = 0;
    double window_excluded_ = 0;
    double excluded_from_ = 0;
    double worst_ = 0;
    double total_frames_ = 0;
    double total_seconds_ = 0;
    int windows_ = 0;
};

#endif  // VBAM_CORE_TEST_LINK_FPS_METER_H_
