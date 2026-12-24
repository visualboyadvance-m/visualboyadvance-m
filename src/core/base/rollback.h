#ifndef VBAM_CORE_BASE_ROLLBACK_H_
#define VBAM_CORE_BASE_ROLLBACK_H_

// Running frames again: what the rollback link (doc/link-rollback.md) does
// when the other side tells it something it guessed wrong. A frame's
// snapshot is taken before it runs, and what it reads from its frontend
// (buttons, clocks) is recorded; going back restores a snapshot and runs
// the frames since again, reading the same things and showing, playing and
// saving nothing (Emulator::emuReplaying()).

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

class Emulator;

// What one frame read from its frontend, in order, and the switch that
// makes a frame read it back instead.
class FrameTape {
public:
    enum Kind : uint8_t {
        kJoypads = 0, // EmulatorHost::ReadJoypads()
        kJoypad = 1,  // EmulatorHost::ReadJoypad()
        kClock = 2,   // EmulatorHost::GetClock()
        kTime = 3,    // the wall clock, time()
    };
    struct Read {
        Kind kind;
        int64_t value;
    };

    // Recording: what the frame reads is appended to reads().
    void Record() {
        reads_.clear();
        replaying_ = false;
    }
    // Replaying: the frame reads `reads` back, in order.
    void Replay(const std::vector<Read>& reads) {
        reads_ = reads;
        next_ = 0;
        replaying_ = true;
    }
    void Stop() { replaying_ = false; }

    // The frontend put the console into another state between two frames: a
    // state loaded, a rewind, a reset. Going back past it has to come
    // through it again (RollbackHistory::Rollback()).
    void MarkChanged() { changed_ = true; }
    bool TakeChanged() {
        const bool changed = changed_;
        changed_ = false;
        return changed;
    }

    bool replaying() const { return replaying_; }
    const std::vector<Read>& reads() const { return reads_; }

    // A read: recorded, or, replaying, the next of its kind that was. A
    // frame that reads more than it did the first time (the corrected
    // history took another path) gets the last of that kind again.
    int64_t Take(Kind kind, int64_t live);

private:
    std::vector<Read> reads_;
    size_t next_ = 0;
    bool replaying_ = false;
    bool changed_ = false;
};

// The last frames' snapshots and reads, and going back to one of them.
class RollbackHistory {
public:
    // State of the caller's own (the link's) that goes with each snapshot.
    using SaveExtra = std::function<void(std::vector<uint8_t>&)>;
    using LoadExtra = std::function<void(const std::vector<uint8_t>&)>;

    // Keeps the last `window` frames. Sets the emulator's tape.
    RollbackHistory(Emulator& emu, size_t window, SaveExtra save = nullptr,
        LoadExtra load = nullptr);
    ~RollbackHistory();

    // Before frame `frame` runs: its snapshot, and the recording of its
    // reads. Frames are numbered by the caller, one after another.
    bool BeginFrame(int64_t frame);

    // The frames there are snapshots of: [oldest(), newest()].
    int64_t oldest() const { return frames_.empty() ? -1 : frames_.front().number; }
    int64_t newest() const { return frames_.empty() ? -1 : frames_.back().number; }
    size_t window() const { return window_; }

    // Between frames, the next being newest() + 1: back to the start of
    // `frame`, then the frames from it to newest() run again (run_frame runs
    // the one numbered), muted, with their recorded reads and new
    // snapshots, which leaves the emulator at the start of the next frame
    // again. false, with nothing done, if there is no snapshot of `frame`.
    bool Rollback(int64_t frame, const std::function<void(int64_t)>& run_frame);

    // Frames run again since the start, for the report.
    int64_t frames_replayed() const { return replayed_; }

private:
    struct Frame {
        int64_t number = 0;
        std::vector<uint8_t> snapshot;
        std::vector<uint8_t> extra;
        std::vector<FrameTape::Read> reads;
        // It starts in its snapshot's state whatever the frames before it
        // led to: the frontend put the console there.
        bool changed = false;
    };

    // The reads of the frame that has just run, to its entry.
    void KeepReads();

    Emulator& emu_;
    size_t window_;
    SaveExtra save_;
    LoadExtra load_;
    FrameTape tape_;
    // The newest frame's reads are on the tape, not yet in its entry.
    bool recording_ = false;
    std::deque<Frame> frames_;
    // Snapshot buffers of frames that left the window, for reuse.
    std::vector<std::vector<uint8_t>> spare_;
    int64_t replayed_ = 0;
};

#endif  // VBAM_CORE_BASE_ROLLBACK_H_
