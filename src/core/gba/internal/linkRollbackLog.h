#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACKLOG_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACKLOG_H_

// The rollback link (linkRollback.h) for the links on which any side may
// begin something at any time: the Game Boy's cable
// (linkRollbackGB.h) and the Wireless Adapter (linkRollbackRfu.h).
//
// Each side keeps a log of what its console does that the others can see,
// by the session's time, and tells the others of every entry it adds,
// changes or takes back; the server passes the clients' on to each other.
// A side that hears of an entry for a time it has run goes back there, and
// what it then does otherwise changes its own log.
//
// Each side says how far its own log is firm: it has run that far, and on
// no guess that may still turn out wrong (one that the logs it has do not
// show: the others could not tell); and how many changes of each other
// side's it has taken in. The history is final up to the least of where the
// sides are firm and the time of the earliest change that some side is not
// known to have: all the sides have run that far with the same logs, and
// nothing on its way could still change them.

#include <array>
#include <deque>

#include "core/gba/internal/linkRollback.h"

class LinkRollbackLog : public LinkRollback {
public:
    static constexpr int kMaxPlayers = 4;
    static constexpr size_t kMaxEntry = 32 * 1024;

protected:
    LinkRollbackLog(int player, int players, const std::vector<LinkStream*>& streams);

    using Entry = std::vector<uint8_t>;
    using Log = std::map<int64_t, Entry>;
    const Log& log(int player) const { return log_[player]; }

    // This side's entry at `when`, now or after its last (in place of the
    // one at that very time). The others are told once the time is past.
    void Tell(int64_t when, const Entry& entry);

    // Another side's entry came, changed or went (null: there was none, or
    // is none now): GoBack() if it was used.
    virtual void Changed(int player, int64_t when, const Entry* before, const Entry* after) = 0;
    // The entries of `player` before this time are known: it is firm that
    // far with all that is known here of the others.
    int64_t Known(int player) const;
    // The furthest `player` ever said its log is firm: with all it had taken
    // in then, which may be without the last changes made here. It never goes
    // down, so what is worked out from the log up to there changes only where
    // the log does.
    int64_t SaidFirm(int player) const { return said_firm_[player]; }
    // How far this side's log goes by no open guess.
    virtual int64_t Firm() const { return Now(); }

    int64_t Confirmed() const override;
    int MessageSize(const uint8_t* msg, size_t have) const override;
    bool Handle(int peer, const uint8_t* msg, size_t size) override;
    void BeginReplay(int64_t from) override;
    void ReplayedFrame() override;
    void FinishReplay(int64_t from) override;
    void SendStatus() override;
    void Prune(int64_t from) override;
    void DescribeWait() const override;

private:
    struct Change {
        uint32_t number;
        int64_t when;
    };
    // The time of the earliest change of `player`'s that `side` is not
    // known to have.
    int64_t Unseen(int player, int side) const;
    void NoteChange(int player, int64_t when);
    // Tells of what this side did before `until`.
    void Commit(int64_t until);
    void SendEntry(int64_t when, const Entry& entry);
    void SendGone(int64_t when);

    std::array<Log, kMaxPlayers> log_;
    // This side's log as the others were told of it, where the frames are
    // being run again.
    Log told_;
    // The times this side has entries at that were not told yet.
    std::vector<int64_t> untold_;

    // The changes of each side's log so far, those not known to be with
    // every other side, and how many each has taken in of each other.
    std::array<uint32_t, kMaxPlayers> changes_{};
    std::array<std::deque<Change>, kMaxPlayers> open_;
    std::array<std::array<uint32_t, kMaxPlayers>, kMaxPlayers> seen_{};
    std::array<int64_t, kMaxPlayers> firm_{};
    std::array<int64_t, kMaxPlayers> said_firm_{}; // the furthest of each
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACKLOG_H_
