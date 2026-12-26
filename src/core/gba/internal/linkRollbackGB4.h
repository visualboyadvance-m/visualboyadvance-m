#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB4_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB4_H_

// The rollback link (linkRollback.h) for three or four Game Boys on a Four
// Player Adapter (gbFourPlayer.h).
//
// Each side runs an adapter of its own, from the session's start on. A
// side's log (linkRollbackLog.h) has its game's replies to the adapter's
// packets, an entry where one is not as the one before. They are first
// needed as the next packet begins: a side whose reply has not come by then
// is taken to have sent the same again, which is what its log says, so all
// the sides take it for the same and nothing is guessed that the logs do not
// show.

#include <map>

#include "core/gba/internal/gbFourPlayer.h"
#include "core/gba/internal/linkRollbackLog.h"

class LinkRollbackGB4 : public LinkRollbackLog {
public:
    LinkRollbackGB4(int player, int players, const std::vector<LinkStream*>& streams);

    // The game ran on; whether its port is armed on the external clock, and
    // the byte in it. True with a byte the adapter clocked in.
    bool Tick(int half_cycles, bool listening, uint8_t byte, uint8_t* received);

    const GbFourPlayerAdapter& adapter() const { return st_.port.adapter; }

private:
    using Replies = GbFourPlayerReply[GbFourPlayerAdapter::kPlayers];

    struct State {
        int64_t now;
        GbFourPlayerPort port;
    };
    // The replies a packet began with.
    struct Used {
        int64_t end; // of the packet they are to
        Replies replies;
    };

    // The players' replies to the packet that ended then, by their logs.
    void Gather(int64_t end, Replies& replies) const;

    void SaveState(std::vector<uint8_t>& out) const override;
    void LoadState(const std::vector<uint8_t>& in) override;
    int64_t Now() const override { return st_.now; }
    void Changed(int player, int64_t when, const Entry* before, const Entry* after) override;
    void Received() override;
    void Prune(int64_t from) override;
    bool Settled(int64_t from) const override;
    // No side's part differs from the others'.
    int Lead() const override { return 0; }

    State st_;
    std::map<int64_t, Used> used_; // by when they were needed
    bool changed_ = false;         // a log did since used_ was last held against them
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB4_H_
