#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB_H_

// The rollback link (linkRollback.h) for the Game Boy's cable, two players.
//
// A side's log (linkRollbackLog.h) has the state of its serial port: whether
// it is armed on the external clock, with what byte, and each transfer it
// starts on its own. From the two logs both sides work out the same way what
// becomes of a transfer (Resolve()): the listening side takes the byte at
// its end, the clocking one gets the listener's byte, guessed (linkGuess.h)
// where the listener's log is not known that far yet.

#include <map>

#include "core/gba/internal/linkGuess.h"
#include "core/gba/internal/linkRollbackLog.h"

class LinkRollbackGB : public LinkRollbackLog {
public:
    LinkRollbackGB(int player, const std::vector<LinkStream*>& streams);

    // The game started a transfer on its own clock: its byte, and the half
    // machine cycles until its last bit is through.
    void Start(uint8_t byte, int half_cycles);
    // The last bit of it is through: true with the byte it got, or false
    // while it goes on: the other game, which has been listening on and
    // off, is about to again.
    bool Finish(uint8_t* byte);
    // The game ran on; whether its port is armed on the external clock, and
    // the byte in it. True with a byte the other side clocked in.
    bool Tick(int half_cycles, bool armed, uint8_t byte, uint8_t* received);

private:
    // An entry of a log: a change of the port.
    struct Port {
        bool armed = false;
        bool start = false; // a transfer begins
        uint8_t byte = 0;
        int32_t ticks = 0; // of the transfer
    };
    static Entry Write(const Port& port);
    static Port Read(const Entry& entry);

    // What becomes of a transfer.
    struct Outcome {
        bool known = false;
        bool met = false; // the other side was listening
        uint8_t byte = 0xff;
        int64_t end = 0; // where not known: it goes on until then at least
    };
    // The transfer `player` starts at `start`, by the other side's log,
    // which is known up to `known`.
    Outcome Resolve(int player, int64_t start, int64_t end, int64_t known) const;

    // This side's transfers as they came out for its game.
    struct Used {
        uint8_t mine = 0, theirs = 0xff;
        bool met = false;
        bool open = false;   // not as the other side's log here has it
        int64_t firm = 0;    // where open: it is known up to then
        int64_t natural = 0; // their end, had the other side listened
        int64_t end = 0;     // when the game got the byte
        int64_t polled = 0;  // when it was last told to go on
        LinkGuess::Step step;
        LinkGuess::Votes votes;
    };
    uint8_t Guess(int64_t start, Used& used, bool* met);
    bool Right(const Used& used, const Outcome& o) const;

    struct State {
        int64_t now = 0;
        int64_t handled = -1; // the other side's transfers up to then are done
        bool busy = false;    // a transfer of this side's, from `start` on
        int64_t start = 0, end = 0;
        int64_t polled = 0; // when the game was last told that it goes on
        uint8_t mine = 0;
        bool armed = false; // the port, as in the log
        uint8_t byte = 0;
        LinkGuess::Step step; // the last transfer started
    };

    void SaveState(std::vector<uint8_t>& out) const override;
    void LoadState(const std::vector<uint8_t>& in) override;
    int64_t Now() const override { return st_.now; }
    int64_t Firm() const override;
    void Changed(int player, int64_t when, const Entry* before, const Entry* after) override;
    void Received() override;
    void LearnFinal() override;
    void Prune(int64_t from) override;
    bool Settled(int64_t from) const override;
    int Lead() const override { return leader_ == player_ ? 1 : -1; }

    void FindIncoming();

    State st_;
    std::map<int64_t, Used> used_; // by their start
    // The other side's next transfer after st_.handled.
    int64_t incoming_ = kRollbackNever;
    LinkGuess guess_;
    int64_t learned_ = -1;
    // Who clocked the last transfer that met a listener.
    int leader_ = 0;
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACKGB_H_
