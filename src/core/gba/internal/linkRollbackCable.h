#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACKCABLE_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACKCABLE_H_

// The rollback link (linkRollback.h) for the GBA's cable, two to four
// players.
//
// The master (player 1) sends each transfer it starts, stamped with the
// session's time; a slave applies it at that time, going back to do so, and
// answers with the word it put on the cable then and a hash of the
// transfers it had seen up to it. The master completes each transfer with
// the slaves' words where it has them, guesses where not, and goes back
// when an answer to the history it ran shows a wrong guess. With more than
// one slave the master tells them what it completed each transfer with, and
// they take the others' words from that. So the history is the master's,
// and it is final up to the first transfer with a word that no answer to it
// confirms.
//
// In normal mode the word goes one way (linkNormal.h): such a transfer is one
// of the same history, but the master has no answers to it to guess.

#include <array>

#include "core/gba/internal/linkGuess.h"
#include "core/gba/internal/linkRollback.h"

class GBA;

class LinkRollbackCable : public LinkRollback {
public:
    LinkRollbackCable(int player, int players, const std::vector<LinkStream*>& streams);
    ~LinkRollbackCable() override;

    // The game wrote SIOCNT.
    void Start(GBA& gba, uint16_t siocnt);
    // The game wrote RCNT, which holds `rcnt` now.
    void PinsWritten(GBA& gba, uint16_t rcnt);
    // The game ran `ticks`.
    void Update(GBA& gba, int ticks);

private:
    static constexpr int kMaxPlayers = 4;

    // A slave's word in a transfer, as the master has it.
    struct Answer {
        uint64_t key = 0; // what its answer must be for (ReplyKey)
        uint16_t used_word = 0;
        bool replied = false; // its answer
        uint16_t reply_word = 0;
        uint64_t reply_key = 0;
        // Its newest answer, whatever history it answers.
        bool last_replied = false;
        uint16_t last_word = 0;
        uint64_t last_key = 0;
        bool hinted = false; // its answer in another history, at hint_start
        uint16_t hint_word = 0;
        int64_t hint_start = 0;
        LinkGuess::Votes votes; // the guess at it, as last made
        bool reguessed = false; // guessed wrong before (VBAM_ROLLBACK_TRACE=4)
        bool known() const { return replied && reply_key == key; }
    };
    // A transfer as the master has it.
    struct MasterTransfer {
        int64_t start = 0, end = 0;
        uint32_t word = 0;
        uint8_t speed = 0; // or kNormal and its link_normal::Mode()
        bool started = false; // in the history as it is
        bool used = false;    // completed in it, with the used_words
        std::array<Answer, kMaxPlayers> slave;
        LinkGuess::Step step; // for the guesses
        bool sent = false;    // as the slaves were last told
        int64_t sent_start = 0;
        uint32_t sent_word = 0;
        uint8_t sent_speed = 0;
        bool words_sent = false;
        std::array<uint16_t, kMaxPlayers> sent_words{};
    };
    // A transfer as a slave was told of it.
    struct SlaveTransfer {
        int64_t start = 0;
        uint32_t word = 0;
        uint8_t speed = 0;
        bool replied = false; // the answer last sent
        uint16_t reply_word = 0;
        uint64_t reply_key = 0;
        // The other slaves' words, as the master has them, and as used.
        bool told = false;
        std::array<uint16_t, kMaxPlayers> words{};
        bool used = false;
        std::array<uint16_t, kMaxPlayers> used_words{};
    };
    // The link's part of a frame's snapshot.
    struct State {
        int64_t now = 0;   // the session's time, in cycles
        uint32_t next = 0; // master: transfers started; slave: completed
        // The hash of the history as each slave has seen it: its own words
        // are not in it.
        uint64_t chain[kMaxPlayers] = {};
        bool busy = false; // a transfer in progress
        uint32_t cur = 0;
        int64_t cur_start = 0, cur_end = 0;
        uint32_t cur_master = 0;
        uint16_t cur_slave = 0;
        uint8_t cur_speed = 0;
        uint32_t passed[2] = {}; // the normal mode words before, the last first
        bool cur_absent = false; // slave: its port is not on the cable
        // General-Purpose mode: the RCNT the other sides were last told of,
        // whether the one from before the session has been looked at, and
        // SI as it last read, for its falling edge's interrupt.
        uint16_t pins = 0;
        bool pins_begun = false;
        bool si = false, si_valid = false;
    };

    void SaveState(std::vector<uint8_t>& out) const override;
    void LoadState(const std::vector<uint8_t>& in) override;
    int64_t Now() const override { return st_.now; }
    int64_t Confirmed() const override;
    int MessageSize(const uint8_t* msg, size_t have) const override;
    bool Handle(int peer, const uint8_t* msg, size_t size) override;
    void BeginReplay(int64_t from) override;
    void FinishReplay(int64_t from) override;
    void LearnFinal() override;
    void Prune(int64_t from) override;
    void DescribeWait() const override;
    bool Settled(int64_t from) const override;

    bool HandleTransfer(const uint8_t* msg, bool normal);
    bool HandleTruncate(const uint8_t* msg);
    bool HandleReply(int slave, const uint8_t* msg);
    bool HandleWords(const uint8_t* msg);
    bool HandlePins(int peer, const uint8_t* msg, bool set);

    // General-Purpose mode, in which the cable's four lines are pins the
    // games drive and read: each side tells the others what its game writes
    // to RCNT and when, and reads its input pins from the others' RCNT as
    // it was at its own time, going back where that came late.
    std::map<int64_t, uint16_t> pins_out_, pins_in_[kMaxPlayers];
    // What was told of the frames being run again (BeginReplay()).
    std::map<int64_t, uint16_t> pins_told_;
    // The latest time this side's game was in the mode.
    int64_t pins_read_ = -1;
    bool in_pins_ = false;
    void TellPins(uint16_t rcnt);
    void ReadPins(GBA& gba, bool interrupt);
    void SendPins(int64_t when, uint16_t rcnt);
    void GoBackForPins(int64_t when);
    bool PeersDrivePins() const;

    void BeginTransfer(GBA& gba, uint16_t siocnt);
    void CompleteTransfer(GBA& gba);
    // Normal mode.
    static constexpr uint8_t kNormal = 0x80;
    void BeginNormal(GBA& gba, uint16_t siocnt);
    void CompleteNormal(GBA& gba);
    void SendTransfer(uint32_t n, MasterTransfer& t);
    void SendWords(uint32_t n, MasterTransfer& t);
    // Every slave's word in it is confirmed.
    bool Confirmed(const MasterTransfer& t) const;

    // The guesses at each slave's words (linkGuess.h), which learn from the
    // final history.
    std::array<LinkGuess, kMaxPlayers> guess_;
    uint16_t Guess(int slave, uint32_t n);
    // The slave answered it in another history, at the same moment.
    static bool Hinted(const MasterTransfer& t, int slave)
    {
        return t.slave[slave].hinted && t.slave[slave].hint_start == t.start;
    }

    State st_;
    std::map<uint32_t, MasterTransfer> mx_;
    std::map<uint32_t, SlaveTransfer> sx_;
    // A slave: the other slaves' words in the newest transfer pruned.
    std::array<uint16_t, kMaxPlayers> pruned_words_;
    // The newest pruned transfer, for the place of the next.
    LinkGuess::Step pruned_step_;
    // Transfers before this one have been learned from.
    uint32_t learned_ = 0;
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACKCABLE_H_
