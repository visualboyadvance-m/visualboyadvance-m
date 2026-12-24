#ifndef VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_
#define VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_

// The rollback link (doc/link-rollback.md) for the GBA multiplayer cable
// with two players: each game runs on its own machine without waiting for
// the other, on a guess of what the other's link registers hold, and goes
// back and runs its frames again when the truth comes in.
//
// The master (player 1) sends each transfer it starts, stamped with the
// session's time; the slave applies it at that time, going back to do so,
// and answers with the word it put on the cable then and a hash of the
// transfers it had seen up to it. The master completes each transfer with
// the slave's word if it has it, a guess if not, and goes back when an
// answer to the history it ran shows a wrong guess. Each tells the other
// how far it has run and how far its history is final; a side that runs
// too far past the other's final history waits.

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

#include <SFML/System/Clock.hpp>
#include <SFML/System/Time.hpp>

#include "core/base/rollback.h"
#include "core/gba/gbaLink.h"

class GBA;
class LinkStream;

class LinkRollback {
public:
    // player: 0, the master, or 1. The stream is the connection, in a
    // session (LinkStream::Begin()), which the protocol has to itself.
    LinkRollback(int player, LinkStream& stream);
    ~LinkRollback();

    // The game wrote SIOCNT.
    void Start(GBA& gba, uint16_t siocnt);
    // The game wrote RCNT, which holds `rcnt` now.
    void PinsWritten(GBA& gba, uint16_t rcnt);
    // The game ran `ticks`.
    void Update(GBA& gba, int ticks);

    // Between two frames: takes in what the other side sent, runs frames
    // again if it showed a guess wrong, and runs the next frame with
    // run_frame, or waits up to a frame's time for the other side and runs
    // none. false, having run none, once the session is over (why()).
    bool Frame(GBA& gba, int ticks, const std::function<void(int)>& run_frame);

    // Between two frames, with `ms` milliseconds to spare: takes in what
    // the other side sends as it comes and runs frames again for it.
    void Idle(GBA& gba, int ms, const std::function<void(int)>& run_frame);

    // Held up by the other side, which has said nothing for a while: true
    // whenever it is time to say so (again: the frontends take a message
    // down after 3 seconds, and the game goes on standing still).
    bool TakeHeldUp();

    // Tells the other side the session is over.
    void Goodbye();

    const char* why() const { return why_; }
    const LinkRollbackStats& stats() const { return stats_; }
    void set_frame_hook(LinkRollbackFrameHook hook) { frame_hook_ = hook; }

private:
    // A transfer as the master has it.
    struct MasterTransfer {
        int64_t start = 0, end = 0;
        uint16_t word = 0;
        uint8_t speed = 0;
        uint64_t chain = 0;    // the history's hash up to it
        uint64_t key = 0;      // what the slave's answer must be for (ReplyKey)
        bool started = false;  // in the history as it is
        bool used = false;     // completed in it, with used_word
        uint16_t used_word = 0;
        bool replied = false;  // the slave's answer
        uint16_t reply_word = 0;
        uint64_t reply_chain = 0;
        // The slave's newest answer, whatever history it answers.
        bool last_replied = false;
        uint16_t last_word = 0;
        uint64_t last_chain = 0;
        bool hinted = false;   // its answer in another history, at hint_start
        uint16_t hint_word = 0;
        int64_t hint_start = 0;
        uint8_t pos = 0;       // its place in its burst of transfers
        bool sent = false;     // as the slave was last told
        int64_t sent_start = 0;
        uint16_t sent_word = 0;
        uint8_t sent_speed = 0;
        bool reguessed = false; // guessed wrong before (VBAM_ROLLBACK_TRACE=4)
    };
    // A transfer as the slave was told of it.
    struct SlaveTransfer {
        int64_t start = 0;
        uint16_t word = 0;
        uint8_t speed = 0;
        bool replied = false;  // the answer last sent
        uint16_t reply_word = 0;
        uint64_t reply_chain = 0;
    };
    // The link's part of a frame's snapshot.
    struct State {
        int64_t now = 0;        // the session's time, in cycles
        uint32_t next = 0;      // master: transfers started; slave: completed
        uint64_t chain = 0;
        bool busy = false;      // a transfer in progress
        uint32_t cur = 0;
        int64_t cur_start = 0, cur_end = 0;
        uint16_t cur_master = 0, cur_slave = 0;
        bool cur_absent = false; // slave: its port is not on the cable
        // General-Purpose mode: the RCNT the other side was last told of,
        // whether the one from before the session has been looked at, and
        // SI as it last read, for its falling edge's interrupt.
        uint16_t pins = 0;
        bool pins_begun = false;
        bool si = false, si_valid = false;
    };

    void SaveState(std::vector<uint8_t>& out) const;
    void LoadState(const std::vector<uint8_t>& in);

    // General-Purpose mode, in which the cable's four lines are pins the
    // games drive and read: each side tells the other what its game writes
    // to RCNT and when, and reads its input pins from the other's RCNT as
    // it was at its own time, going back where that came late.
    std::map<int64_t, uint16_t> pins_out_, pins_in_;
    // The latest time this side's game was in the mode.
    int64_t pins_read_ = -1;
    bool in_pins_ = false;
    void TellPins(GBA& gba, uint16_t rcnt);
    void ReadPins(GBA& gba, bool interrupt);
    void SendPins(int64_t when, uint16_t rcnt);
    void GoBackForPins(int64_t when);
    bool PeerDrivesPins() const;

    void BeginTransfer(GBA& gba, uint16_t siocnt);
    void CompleteTransfer(GBA& gba);
    // The guesses at the slave's word: as it last was, the master's own
    // word in the transfer, the master's word in the one before, the
    // slave's word in the same place of the burst before, or its answer
    // to this transfer in another history (a hint). Each is scored on the
    // final history (Score()), for each place in a burst of transfers
    // apart (a game's packet: in Pokémon's the first word is a checksum
    // of both sides' last packet, which only the master's own word
    // guesses right, and the rest are the slave's own), and Guess() takes
    // the best.
    enum { kGuessLastReply, kGuessMasterWord, kGuessMasterBefore, kGuessSamePlace, kGuessHint, kGuesses };
    uint16_t Guess(uint32_t n) const;
    // The slave answered it in another history, at the same moment.
    bool Hinted(const MasterTransfer& t) const { return t.hinted && t.hint_start == t.start; }
    uint16_t LastReply(uint32_t n) const;
    uint16_t Candidate(int which, uint32_t n) const;
    void Score(uint32_t n, uint16_t word);
    static constexpr int kPositions = 16;
    double score_[kPositions][kGuesses] = {};
    // What the slave answered after the same few words, learned from its
    // replies: the master's two words before, the slave's word before and
    // the master's word in the transfer. It knows the turns of a game's
    // protocol that the three guesses miss (the master starting a command
    // while the slave still sends its last), and goes first when it has
    // seen the context. Learned from the final history (LearnFinal()).
    struct Seen {
        uint16_t word[3] = {};
        uint32_t count[3] = {};
    };
    std::unordered_map<uint64_t, Seen> seen_;
    uint64_t Context(uint32_t n) const;
    void Learn(uint32_t n, uint16_t word);

    // Takes in what has arrived; false once the session is over.
    bool Receive();
    bool Handle(const uint8_t* msg);
    void GoBack(int64_t when, const char* why);
    bool Rollback(GBA& gba, const std::function<void(int)>& run_frame);

    // The time up to which this side's history is final.
    int64_t Confirmed() const;
    // Frames this side may run past it.
    int Window() const;
    // VBAM_ROLLBACK_TRACE=3: why it waits.
    void TraceWait() const;
    bool FrameBody(GBA& gba, int ticks, const std::function<void(int)>& run_frame);
    // Runs the next frame (silent: one to catch up, unseen and unheard).
    bool CheckReplay(GBA& gba, const std::function<void(int)>& run_frame);
    bool RunFrame(GBA& gba, int ticks, bool silent, const std::function<void(int)>& run_frame);
    void Prune();

    void Put(const uint8_t* msg, size_t size);
    void SendTransfer(uint32_t n, const MasterTransfer& t);
    void SendHorizon();
    // When the last stop of either side ended, by this side's clock.
    uint32_t stop_ended_ = 0;
    // How long the other side has said nothing.
    uint32_t QuietMs() const { return WallMs() - peer_wall_rx_; }
    // When a held up side last said where it is.
    uint32_t quiet_sent_ = 0;
    bool held_up_ = false;
    uint32_t held_up_told_ = 0; // when it was said, 0: not yet
    bool Flush();
    bool End(const char* why);
    uint32_t WallMs() const { return (uint32_t)wall_.getElapsedTime().asMilliseconds() + 1; }

    const int player_;
    LinkStream& stream_;
    std::unique_ptr<RollbackHistory> history_;
    State st_;

    std::map<uint32_t, MasterTransfer> mx_;
    std::map<uint32_t, SlaveTransfer> sx_;
    // The newest answer pruned with its transfer, for the guesses.
    uint16_t last_reply_ = 0xffff;
    // And its start and place in its burst, for the next one's.
    int64_t pruned_start_ = INT64_MIN / 2;
    uint8_t pruned_pos_ = 0;
    // Transfers before this one have been learned from.
    uint32_t learned_ = 0;
    void LearnFinal();

    // Frames: their numbers, start times and ticks, for going back.
    int64_t frame_ = 0;
    std::map<int64_t, std::pair<int64_t, int>> frames_;

    // Where to go back to before the next frame (INT64_MAX: nowhere).
    int64_t back_to_;
    const char* back_why_ = "";
    bool replaying_ = false;

    // The other side: how far it has run and its history is final, at
    // what time of its clock it said so, and when that arrived.
    int64_t peer_now_ = 0, peer_final_ = 0;
    uint32_t peer_wall_ = 0, peer_wall_rx_ = 0;
    double rtt_ms_ = 0;
    sf::Clock wall_;

    // When the last status line went (VBAM_ROLLBACK_TRACE=3).
    uint32_t status_at_ = 0;
    // The frame from which the clocks may let a frame go again.
    int64_t next_skip_ = 0;
    // The wall clock as the last frame call returned, how long that call
    // waited in the sound driver, and the time the host has to spare on
    // average: that and what it takes between a return and the next call.
    uint32_t returned_ms_ = 0;
    double sound_ms_ = 0;
    double idle_ms_ = 0;

    std::vector<uint8_t> out_;
    const char* why_ = "";
    bool ended_ = false;
    LinkRollbackStats stats_{};
    LinkRollbackFrameHook frame_hook_ = nullptr;
    // The frames from 0 to this (not included) that can no longer change.
    int64_t FinalFrames() const;
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKROLLBACK_H_
