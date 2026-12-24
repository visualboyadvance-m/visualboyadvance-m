#include "core/base/rollback.h"

#include <utility>

#include "core/base/system.h"

int64_t FrameTape::Take(Kind kind, int64_t live)
{
    if (!replaying_) {
        reads_.push_back({ kind, live });
        return live;
    }
    // The next read of this kind from where the frame is.
    int64_t last = live;
    bool any = false;
    for (size_t i = next_; i < reads_.size(); i++) {
        if (reads_[i].kind == kind) {
            next_ = i + 1;
            return reads_[i].value;
        }
    }
    // None left: the last of its kind, if the frame read it at all.
    for (size_t i = reads_.size(); i-- > 0;) {
        if (reads_[i].kind == kind) {
            last = reads_[i].value;
            any = true;
            break;
        }
    }
    return any ? last : live;
}

#ifndef __LIBRETRO__ // no snapshots there (Emulator::emuSnapshot())

RollbackHistory::RollbackHistory(Emulator& emu, size_t window, SaveExtra save, LoadExtra load)
    : emu_(emu)
    , window_(window < 1 ? 1 : window)
    , save_(std::move(save))
    , load_(std::move(load))
{
    emu_.emuTape = &tape_;
}

RollbackHistory::~RollbackHistory()
{
    if (emu_.emuTape == &tape_)
        emu_.emuTape = nullptr;
}

void RollbackHistory::KeepReads()
{
    if (recording_ && !frames_.empty())
        frames_.back().reads = tape_.reads();
    recording_ = false;
}

bool RollbackHistory::BeginFrame(int64_t frame)
{
    KeepReads();
    Frame entry;
    entry.number = frame;
    entry.changed = tape_.TakeChanged();
    if (frames_.size() >= window_) {
        entry.snapshot = std::move(frames_.front().snapshot);
        entry.extra = std::move(frames_.front().extra);
        frames_.pop_front();
    } else if (!spare_.empty()) {
        entry.snapshot = std::move(spare_.back());
        spare_.pop_back();
    }
    // They are all about as long: grown to it by itself, a new one would
    // take up to twice the memory, which a 32-bit program may not have.
    if (!frames_.empty() && entry.snapshot.empty())
        entry.snapshot.reserve(frames_.back().snapshot.size() + 1024);
    if (!emu_.emuSnapshot(entry.snapshot))
        return false;
    if (save_)
        save_(entry.extra);
    frames_.push_back(std::move(entry));
    tape_.Record();
    recording_ = true;
    return true;
}

bool RollbackHistory::Rollback(int64_t frame, const std::function<void(int64_t)>& run_frame)
{
    KeepReads();
    if (frames_.empty() || frame < oldest() || frame > newest())
        return false;
    const size_t from = (size_t)(frame - oldest());
    for (size_t i = from; i < frames_.size(); i++) {
        Frame& f = frames_[i];
        // Muted from here: a Game Boy state load draws its picture.
        tape_.Replay(f.reads);
        if (i == from) {
            if (!emu_.emuRestore(f.snapshot))
                return false;
            if (load_)
                load_(f.extra);
        } else if (f.changed) {
            if (!emu_.emuRestore(f.snapshot))
                return false;
            if (save_)
                save_(f.extra);
        } else {
            // This frame's start as the corrected history has it.
            if (!emu_.emuSnapshot(f.snapshot))
                return false;
            if (save_)
                save_(f.extra);
        }
        run_frame(f.number);
        replayed_++;
    }
    tape_.Stop();
    return true;
}

#endif  // !defined(__LIBRETRO__)
