#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACKRFU_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACKRFU_H_

// The rollback link (linkRollback.h) for the Wireless Adapter, two to four
// players.
//
// What the adapters tell each other goes into the logs (linkRollbackLog.h)
// at a fixed rate: at each exchange a side adds an entry with what its
// adapter has for the others, if it has something, and gives its own what
// has come due from theirs.
//
// An adapter takes a while to bring something to another, and the games
// make do with that, unlike on a cable. So an entry says when it is due,
// which is as long after it as the way to the other sides takes, up to a
// limit. What comes in time for that is never wrong, and nothing is guessed;
// a side goes back for what came later than that.

#include <functional>
#include <map>

#include "core/gba/internal/linkRollbackLog.h"

class LinkRollbackRfu : public LinkRollbackLog {
public:
    // The adapter's side of it (gbaLink.cpp).
    struct Adapter {
        // Its state, for the snapshots.
        std::function<void(std::vector<uint8_t>&)> save;
        std::function<void(const uint8_t*, size_t)> load;
        // What it has for the others at an exchange: the state of it they
        // see, and the data for them, empty if there is none.
        std::function<void(std::vector<uint8_t>& state, std::vector<uint8_t>& data)> collect;
        // Another's, to take in at an exchange: its state at every one, its
        // data once.
        std::function<void(int player, const std::vector<uint8_t>& state)> take_state;
        std::function<void(int player, const uint8_t* data, size_t size)> take_data;
    };

    LinkRollbackRfu(int player, int players, const std::vector<LinkStream*>& streams, Adapter adapter);

    // The game ran `ticks`; true if there was an exchange.
    bool Update(int ticks);

private:
    // The cycles between two exchanges (UpdateRFUSocket()'s).
    static constexpr int64_t kExchange = 3000;

    void SaveState(std::vector<uint8_t>& out) const override;
    void LoadState(const std::vector<uint8_t>& in) override;
    int64_t Now() const override { return now_; }
    void Changed(int player, int64_t when, const Entry* before, const Entry* after) override;
    void Received() override;
    bool Settled(int64_t from) const override;
    void DescribeWait() const override;
    // Neither side's data waits for the other's: level.
    int Lead() const override { return 0; }

    void Exchange();
    // How long after `when` an entry is due.
    int64_t Delay(int64_t when) const;

    Adapter adapter_;

    // The snapshot's.
    int64_t now_ = 0;
    int64_t next_ = kExchange;
    int64_t due_ = 0;            // the last entry's
    std::vector<uint8_t> told_;  // the state in it
    struct Other {
        int64_t taken = -1; // its last entry taken in
        std::vector<uint8_t> state;
    };
    std::array<Other, kMaxPlayers> others_;

    // The delay from a time on: chosen as the frames first run, the same
    // for them when they are run again.
    std::map<int64_t, int64_t> delays_;
    uint32_t settled_ms_ = 0; // since when it has been longer than needed
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACKRFU_H_
