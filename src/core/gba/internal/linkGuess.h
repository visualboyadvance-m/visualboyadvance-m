#ifndef VBAM_CORE_GBA_INTERNAL_LINKGUESS_H_
#define VBAM_CORE_GBA_INTERNAL_LINKGUESS_H_

// Guessing what the other side of a link sends (linkRollback.h), knowing
// nothing of the game: from the words the two have exchanged, one each a
// transfer, in packets of transfers close together (a burst).
//
// A number of simple ways of guessing (experts) each name a word: what was
// sent before in the same place, this side's own words sent back, counters,
// sums of the last packet, what came after the same words before. Each is
// scored by how its guesses came out, as they were made, with the newest
// words of the other side guesses themselves; apart for each place in a
// packet, as a packet's header, body and checksum go by different rules.
// The word with the most weight behind it is the experts' guess.
//
// Beside them goes a much simpler guesser (Rules), which takes the best of
// a few rules. In real play it does better in some games than the experts,
// who were tuned on the recorded sessions, and worse in others. So both
// guess, and whichever has been right more where they differed is taken.
//
// No dependencies: the tests run it over recorded sessions
// (link_guess_test.cpp).

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

class LinkGuess {
public:
    struct Step {
        int64_t time = INT64_MIN / 2; // when it started, in the GBA's cycles
        uint16_t mine = 0;            // the word this side sent
        uint16_t theirs = 0;          // the other's, or the guess at it
        uint8_t pos = 0;              // its place in its burst
        uint8_t still = 0;            // this side's word was the same so often
        uint8_t place = 0;            // as pos, by the time between them only
        bool replied = false;         // the other side has told a word for it,
        uint16_t reply = 0;           // if maybe in another history
    };

    // The step after `last`, its place in its burst. A burst is transfers
    // less than a quarter of a frame apart; in a game that never stops
    // sending, what begins as this side's word changes after a while of
    // staying the same.
    static Step Next(const Step& last, int64_t time, uint16_t mine)
    {
        Step s;
        s.time = time;
        s.mine = mine;
        s.still = mine == last.mine ? (uint8_t)std::min(last.still + 1, 255) : 0;
        s.pos = (uint8_t)std::min(last.pos + 1, 255);
        s.place = (uint8_t)(time - last.time > kFrame / 4 ? 0 : std::min(last.place + 1, kRulePlaces - 1));
        if (time - last.time > kFrame / 4 || (last.pos >= kStream && last.still >= kIdle && !s.still)) {
            // Past a stream's length for good, or the next would not be told.
            s.pos = 0;
        }
        return s;
    }

    enum : int {
        // Rules.
        kMine0,                       // this side's word in the transfer, and
        kMineLast = kMine0 + 4,       // in the four before
        kLast,                        // the other's last
        kLast2,                       // and the one before
        kPlace1,                      // in the same place a burst ago
        kPlace2,                      // two bursts ago
        kPlace3,
        kPlace4,
        kCount1,                      // counting on from there
        kCount2,                      // the same, every other burst
        kCountLast,                   // counting on from the last word
        kMinePlace1,                  // this side's in the same place a burst ago
        kMinePlace2,
        kMinePlace3,
        kSumMine,                     // sums of the last burst
        kSumTheirs,
        kSumBoth,
        kSumBothNot,
        kSoFar,                       // of the other's words in this one so far
        kSoFarNeg,
        kSoFarNot,
        kSoFarXor,
        kSoFarMineNeg,                // and of this side's
        kPhase,                       // their packets come once a frame: the
        kPhaseCount,                  // last one's word, and counting on
        kMatch,                       // after the longest run of the same words
        // Context tables.
        kTables,
        kNumTables = 9,
        kExperts = kTables + kNumTables,
    };
    // An expert's vote counts by how sure it is, in as many steps.
    static constexpr int kSure = 3;

    // What each expert said for one transfer.
    struct Votes {
        std::array<uint16_t, kExperts> word{};
        std::array<uint8_t, kExperts> sure{}; // 0: no vote
        uint8_t pos = 0;
        bool made = false;
        // What they come to, and a hint against it.
        uint16_t decided = 0, hint = 0;
        bool hinted = false, against = false;
        uint16_t experts = 0, rules = 0; // the two guesses
    };

    // The guess at the word the other side sends in `step` (Next()), after the final history (Final()) and
    // `pending` since, whose words of the other side may be guesses. votes:
    // to hand to Final() with the word it came to be. hint: a word the other
    // side is known to have sent here in a history that did not hold.
    uint16_t Guess(const std::vector<Step>& pending, const Step& step, Votes* votes,
        const uint16_t* hint = nullptr) const
    {
        Votes v;
        Collect(pending, step, v);

        uint16_t word = v.decided = Decide(v);
        if (hint) {
            v.hinted = true;
            v.hint = *hint;
        }
        if (hint && *hint != word) {
            // Its own word, but in a history that may have differed in what
            // it goes by: whichever has been right more where they differed.
            v.against = true;
            if (hint_[Place(step.pos)] + hint_all_ >= 0)
                word = *hint;
        }
        v.experts = word;
        v.rules = rules_.Guess(View{ *this, pending }, step, hint);
        if (experts_[Place(step.pos)] + experts_all_ / 4 < kLead)
            word = v.rules;
        if (votes)
            *votes = v;
        return word;
    }

    // The next transfer of the final history. votes: as they were last
    // made for it, if they were.
    void Final(const Step& step, const Votes* votes)
    {
        if (votes && votes->made && votes->experts != votes->rules) {
            const float better = (float)(votes->experts == step.theirs) - (float)(votes->rules == step.theirs);
            float& at = experts_[Place(step.pos)];
            at = at * 0.98f + better;
            experts_all_ = experts_all_ * 0.98f + better;
        }
        rules_.Final(View{ *this, nothing_ }, step, votes && votes->hinted ? &votes->hint : nullptr);
        if (votes && votes->made && votes->against) {
            const float better = (float)(votes->hint == step.theirs) - (float)(votes->decided == step.theirs);
            float& at = hint_[Place(step.pos)];
            at = at * 0.95f + better;
            hint_all_ = hint_all_ * 0.9f + better * 0.5f;
        }
        if (votes && votes->made) {
            for (int i = 0; i < kExperts; i++) {
                if (!votes->sure[i])
                    continue;
                const double hit = votes->word[i] == step.theirs ? 1 : 0;
                Score& at = place_[Place(step.pos)][i][votes->sure[i] - 1];
                Score& all = all_[i][votes->sure[i] - 1];
                at.Add(hit);
                all.Add(hit);
            }
        }
        std::array<uint64_t, kNumTables> key;
        const View view{ *this, nothing_ };
        Contexts(view, step.mine, step.pos, key);
        for (int i = 0; i < kNumTables; i++) {
            if (!key[i])
                continue;
            if (table_[i].size() > kMaxContexts)
                table_[i].clear(); // a game that never repeats itself
            table_[i][key[i]].Learn(step.theirs);
        }
        NoteStart(step);
        history_.push_back(step);
        if (history_.size() > kHistory) {
            history_.pop_front();
            first_++;
        }
        // For the longest match: where the last few words were seen.
        const uint64_t run = RunKey(View{ *this, nothing_ });
        if (runs_.size() > kMaxContexts)
            runs_.clear();
        if (run)
            runs_[run] = first_ + history_.size();
    }

    size_t size() const { return history_.size(); }

private:
    static constexpr size_t kHistory = 8192;
    static constexpr size_t kMaxContexts = 32768;
    static constexpr int kPlaces = 32;
    static constexpr int64_t kFrame = 280896;
    // Words of a burst past which it is no packet but a stream, and the
    // same words in a row that are the pause between two packets in one.
    static constexpr int kStream = 6, kIdle = 4;
    static constexpr int kRulePlaces = 16;
    // How much more often the experts were right (fading) to be believed.
    static constexpr float kLead = 2;
    static constexpr int kRun = 3; // words a match has at least

    struct Score {
        float rate = 0, seen = 0;
        void Add(double hit)
        {
            seen = std::min(seen + 1.0f, 1000.0f);
            const float step = std::max(1.0f / (seen + 1), 0.04f);
            rate += ((float)hit - rate) * step;
        }
    };
    // What followed a context, the two likeliest words.
    struct Seen {
        uint16_t word[2] = {};
        uint16_t count[2] = {};
        void Learn(uint16_t w)
        {
            if (count[0] && word[0] == w) {
                count[0] = (uint16_t)std::min(count[0] + 1, 255);
                count[1] /= 2;
                return;
            }
            if (count[1] && word[1] == w) {
                if (++count[1] >= count[0]) {
                    std::swap(word[0], word[1]);
                    std::swap(count[0], count[1]);
                }
                return;
            }
            if (!count[0]) {
                word[0] = w;
                count[0] = 1;
                return;
            }
            word[1] = w;
            count[1] = 1;
            count[0] = (uint16_t)std::max(1, count[0] * 3 / 4);
        }
    };

    static int Place(uint8_t pos) { return std::min<int>(pos, kPlaces - 1); }

    // The final history and what is pending after it, from the newest.
    struct View {
        const LinkGuess& guess;
        const std::vector<Step>& pending;
        size_t size() const { return guess.history_.size() + pending.size(); }
        const Step& back(size_t i) const // 0: the newest
        {
            if (i < pending.size())
                return pending[pending.size() - 1 - i];
            i -= pending.size();
            if (i < guess.history_.size())
                return guess.history_[guess.history_.size() - 1 - i];
            return guess.none_;
        }
    };

    // The simple guesser: what came after the same few words, or else the
    // rule that has lately been right most in this place of a packet.
    class Rules {
    public:
        uint16_t Guess(const View& v, const Step& step, const uint16_t* hint) const
        {
            const float* const score = score_[step.place];
            if (hint) {
                // Unless a rule does better in this place: a word that goes
                // with the rest of the history as this side has it (a
                // checksum of both sides' words) is worth more than a true
                // one that does not.
                bool best = score[kHint] > 0.5f;
                for (int i = 0; i < kHint; i++)
                    if (score[i] > score[kHint] + 0.01f)
                        best = false;
                if (best)
                    return *hint;
            }
            const auto it = after_.find(Context(v, step));
            if (it != after_.end()) {
                int best = 0;
                for (int i = 1; i < 3; i++)
                    if (it->second.count[i] > it->second.count[best])
                        best = i;
                return it->second.word[best];
            }
            int best = kReply;
            for (int i = 1; i < kHint; i++)
                if (score[i] > score[best] + 0.01f)
                    best = i;
            return Candidate(best, v, step);
        }
        void Final(const View& v, const Step& step, const uint16_t* hint)
        {
            float* const score = score_[step.place];
            for (int i = 0; i < kHint; i++)
                score[i] = score[i] * 0.9f + (Candidate(i, v, step) == step.theirs ? 0.1f : 0.0f);
            if (hint)
                score[kHint] = score[kHint] * 0.9f + (*hint == step.theirs ? 0.1f : 0.0f);
            if (v.size() < 2)
                return;
            if (after_.size() > 65536)
                after_.clear(); // a game that never repeats itself
            After& a = after_[Context(v, step)];
            int slot = 0;
            for (int i = 0; i < 3; i++) {
                if (a.count[i] && a.word[i] == step.theirs) {
                    a.count[i]++;
                    return;
                }
                if (a.count[i] < a.count[slot])
                    slot = i;
            }
            a.word[slot] = step.theirs;
            a.count[slot] = 1;
        }

    private:
        // The newest word told of; this side's in the transfer, in the one
        // before; the word in the same place of the packet before; a hint.
        enum { kReply, kMine, kMineBefore, kSamePlace, kHint, kRules };
        struct After {
            uint16_t word[3] = {};
            uint32_t count[3] = {};
        };
        static uint16_t Candidate(int rule, const View& v, const Step& step)
        {
            if (rule == kMine)
                return step.mine;
            if (rule == kMineBefore)
                return v.size() ? v.back(0).mine : 0xffff;
            const size_t place = step.place;
            if (rule == kSamePlace && place < v.size() && v.back(place).place >= place) {
                const size_t at = v.back(place).place;
                if (at < v.size() && v.back(at).place == place)
                    return v.back(at).theirs;
            }
            for (size_t i = 0; i < v.pending.size(); i++)
                if (v.back(i).replied)
                    return v.back(i).reply;
            return v.size() > v.pending.size() ? v.back(v.pending.size()).theirs : 0xffff;
        }
        static uint64_t Context(const View& v, const Step& step)
        {
            const Step &a = v.back(0), &b = v.back(1);
            return ((uint64_t)b.mine << 48 | (uint64_t)a.mine << 32 | (uint64_t)a.theirs << 16 | step.mine)
                ^ (step.place + 1) * 0x9E3779B97F4A7C15ull;
        }
        float score_[kRulePlaces][kRules] = {};
        std::unordered_map<uint64_t, After> after_;
    };

    static uint64_t Mix(uint64_t h, uint64_t x)
    {
        h = (h ^ x) * 0x9E3779B97F4A7C15ull;
        return h ^ (h >> 29);
    }

    // Where the bursts before the one at `pos` begin and how long they are,
    // counted back from the newest.
    struct Bursts {
        // The newest step of the burst n back is back(end[n]), of len[n].
        size_t end[5] = {}, len[5] = {};
        int count = 0;
    };
    static Bursts FindBursts(const View& v, uint8_t pos)
    {
        Bursts b;
        size_t at = 0;
        // This burst's steps so far.
        if (pos > 0)
            while (at < v.size() && v.back(at++).pos != 0) { }
        while (b.count < 5 && at < v.size()) {
            const size_t end = at;
            while (at < v.size() && v.back(at).pos != 0)
                at++;
            if (at >= v.size())
                break;
            at++;
            b.end[b.count] = end;
            b.len[b.count] = at - end;
            b.count++;
        }
        return b;
    }
    // The step in place `pos` of the burst n back.
    static const Step* At(const View& v, const Bursts& b, int n, size_t pos)
    {
        if (n >= b.count || pos >= b.len[n])
            return nullptr;
        return &v.back(b.end[n] + b.len[n] - 1 - pos);
    }

    void Contexts(const View& v, uint16_t mine, uint8_t pos, std::array<uint64_t, kNumTables>& key) const
    {
        const Bursts b = FindBursts(v, pos);
        ContextsFor(v, b, mine, pos, key);
    }
    void ContextsFor(const View& v, const Bursts& b, uint16_t mine, uint8_t pos,
        std::array<uint64_t, kNumTables>& key) const
    {
        key.fill(0);
        if (v.size() < 4)
            return;
        const uint64_t p = Mix(0x51ED270B, pos);
        const Step &s0 = v.back(0), &s1 = v.back(1), &s2 = v.back(2), &s3 = v.back(3);
        key[0] = Mix(Mix(Mix(Mix(p, mine), s0.mine), s1.mine), s0.theirs + 0x10000);
        key[1] = Mix(Mix(p + 1, s0.theirs), s1.theirs);
        key[2] = Mix(Mix(Mix(Mix(p + 2, s0.theirs), s1.theirs), s2.theirs), s3.theirs);
        key[3] = Mix(Mix(p + 3, mine), s0.theirs);
        key[4] = Mix(Mix(Mix(Mix(p + 4, mine), s0.mine), s1.mine), s2.mine);
        const Step* const a = At(v, b, 0, pos);
        const Step* const c = At(v, b, 1, pos);
        if (a && c)
            key[5] = Mix(Mix(p + 5, a->theirs), c->theirs);
        if (a)
            key[6] = Mix(Mix(Mix(p + 6, a->theirs), a->mine), mine);
        if (b.count) {
            uint64_t h = p + 7;
            for (size_t i = 0; i < b.len[0] && i < 64; i++)
                h = Mix(h, v.back(b.end[0] + i).theirs);
            key[7] = h;
            h = Mix(p + 8, mine);
            for (size_t i = 0; i < b.end[0] + b.len[0] && i < 64; i++)
                h = Mix(h, v.back(i).mine);
            key[8] = h;
        }
    }

    uint64_t RunKey(const View& v) const
    {
        if (v.size() < (size_t)kRun)
            return 0;
        uint64_t h = 0xA5;
        for (int i = 0; i < kRun; i++)
            h = Mix(h, (uint64_t)v.back(i).theirs << 16 | v.back(i).mine);
        return h | 1;
    }

    // The other side's packets, for a game that sends one a frame: each
    // begins with the first transfer after some point of its frame (its
    // vertical blank, mostly), which the transfers before and after that
    // tell to within their distance. The two consoles' frames are the same
    // length, so that point stays where it is in this one's time.
    struct Start {
        uint64_t number = 0; // of the step it began with
        int64_t at = 0;
        int frames = 0; // since the one before
    };
    void NoteStart(const Step& step)
    {
        const bool changed = history_.empty() || step.theirs != history_.back().theirs;
        const bool apart = !history_.empty() && step.time - history_.back().time > kFrame / 4;
        if ((changed && their_still_ >= kIdle) || apart) {
            Start s;
            s.number = first_ + history_.size();
            // Between the transfer before and this one.
            const int64_t before = history_.empty() ? step.time - kFrame / 4 : std::max(history_.back().time, step.time - kFrame / 4);
            s.at = before + (step.time - before) / 2;
            if (starts_[0].number) {
                const int64_t n = (s.at - starts_[0].at + kFrame / 2) / kFrame;
                s.frames = (int)std::min<int64_t>(n, 1000);
                // A game takes now more, now less time to get to it.
                const int64_t due = starts_[0].at + n * kFrame;
                if (n < 30 && s.at - due < kFrame / 8 && due - s.at < kFrame / 8)
                    s.at = due + (s.at - due) / 8;
            }
            starts_[1] = starts_[0];
            starts_[0] = s;
        }
        their_still_ = changed ? 0 : std::min(their_still_ + 1, 255);
    }
    void Phase(const View& v, int64_t time, Votes& votes) const
    {
        const Start &a = starts_[0], &b = starts_[1];
        if (!a.number || !b.number || b.number < first_)
            return;
        const int64_t begin = a.at;
        if (time < begin)
            return;
        const int64_t frames = (time - begin) / kFrame;
        const int64_t now = begin + frames * kFrame;
        size_t at = 0;
        while (at < v.size() && v.back(at).time >= now)
            at++;
        const uint64_t end = first_ + history_.size();
        const size_t length = (size_t)(a.number - b.number);
        // From the newest packet if that word of it is known.
        const bool newest = frames > 0 && a.number + at < end;
        const uint16_t before = history_[(size_t)(b.number - first_) + std::min(at, length - 1)].theirs;
        const uint16_t word = newest ? history_[(size_t)(a.number - first_) + at].theirs : before;
        votes.word[kPhase] = votes.word[kPhaseCount] = word;
        votes.sure[kPhase] = votes.sure[kPhaseCount] = frames < 2 ? 3 : 2;
        if (newest && a.frames)
            votes.word[kPhaseCount] = (uint16_t)(word + (int)(int16_t)(word - before) * (frames / a.frames));
    }

    void Collect(const std::vector<Step>& pending, const Step& step, Votes& v) const
    {
        const uint16_t mine = step.mine;
        const uint8_t pos = step.pos;
        const View view{ *this, pending };
        v.pos = pos;
        v.made = true;
        auto vote = [&v](int expert, uint16_t word, int sure = kSure) {
            v.word[expert] = word;
            v.sure[expert] = (uint8_t)std::max(1, std::min(sure, (int)kSure));
        };
        vote(kMine0, mine);
        for (size_t i = 0; i < 4 && i < view.size(); i++)
            vote(kMine0 + 1 + (int)i, view.back(i).mine);
        if (view.size() >= 1)
            vote(kLast, view.back(0).theirs);
        if (view.size() >= 2) {
            vote(kLast2, view.back(1).theirs);
            vote(kCountLast, (uint16_t)(2 * view.back(0).theirs - view.back(1).theirs));
        }
        const Bursts b = FindBursts(view, pos);
        const Step* at[5];
        for (int n = 0; n < 5; n++)
            at[n] = At(view, b, n, pos);
        for (int n = 0; n < 4; n++)
            if (at[n])
                vote(kPlace1 + n, at[n]->theirs);
        if (at[0] && at[1])
            vote(kCount1, (uint16_t)(2 * at[0]->theirs - at[1]->theirs));
        if (at[1] && at[3])
            vote(kCount2, (uint16_t)(2 * at[1]->theirs - at[3]->theirs));
        for (int n = 0; n < 3; n++)
            if (at[n])
                vote(kMinePlace1 + n, at[n]->mine);
        if (b.count) {
            uint16_t sm = 0, st = 0;
            for (size_t i = 0; i < b.len[0]; i++) {
                sm = (uint16_t)(sm + view.back(b.end[0] + i).mine);
                st = (uint16_t)(st + view.back(b.end[0] + i).theirs);
            }
            vote(kSumMine, sm);
            vote(kSumTheirs, st);
            vote(kSumBoth, (uint16_t)(sm + st));
            vote(kSumBothNot, (uint16_t)~(sm + st));
        }
        if (pos > 0) {
            uint16_t st = 0, sx = 0, sm = 0;
            for (size_t i = 0; i < view.size(); i++) {
                const Step& s = view.back(i);
                st = (uint16_t)(st + s.theirs);
                sx ^= s.theirs;
                sm = (uint16_t)(sm + s.mine);
                if (s.pos == 0)
                    break;
            }
            vote(kSoFar, st);
            vote(kSoFarNeg, (uint16_t)-st);
            vote(kSoFarNot, (uint16_t)~st);
            vote(kSoFarXor, sx);
            vote(kSoFarMineNeg, (uint16_t)-sm);
        }
        Phase(view, step.time, v);
        const auto run = runs_.find(RunKey(view));
        if (run != runs_.end() && run->second >= first_) {
            // How far back the two runs are the same.
            const size_t next = (size_t)(run->second - first_);
            if (next < history_.size()) {
                size_t same = 0;
                while (same < 32 && same < next && same < view.size()
                    && view.back(same).theirs == history_[next - 1 - same].theirs
                    && view.back(same).mine == history_[next - 1 - same].mine)
                    same++;
                if (same >= (size_t)kRun)
                    vote(kMatch, history_[next].theirs, same >= 24 ? 3 : same >= 8 ? 2 : 1);
            }
        }
        std::array<uint64_t, kNumTables> key;
        ContextsFor(view, b, mine, pos, key);
        for (int i = 0; i < kNumTables; i++) {
            if (!key[i])
                continue;
            auto it = table_[i].find(key[i]);
            if (it == table_[i].end())
                continue;
            const Seen& s = it->second;
            vote(kTables + i, s.word[0], s.count[1] * 2 > s.count[0] || s.count[0] < 2 ? 1 : s.count[0] < 6 ? 2 : 3);
        }
    }

    uint16_t Decide(const Votes& v) const
    {
        uint16_t words[kExperts];
        float weight[kExperts];
        int n = 0;
        for (int i = 0; i < kExperts; i++) {
            if (!v.sure[i])
                continue;
            const Score& at = place_[Place(v.pos)][i][v.sure[i] - 1];
            const Score& all = all_[i][v.sure[i] - 1];
            // By how it did in this place, once that says something.
            const float trust = at.seen / (at.seen + 4);
            const float rate = at.rate * trust + all.rate * (1 - trust);
            // Odds, so that one that is nearly always right is worth more
            // than a few that are right half the time.
            const float w = rate * rate / (1.02f - rate);
            int at_word = 0;
            while (at_word < n && words[at_word] != v.word[i])
                at_word++;
            if (at_word == n) {
                words[n] = v.word[i];
                weight[n++] = 0;
            }
            weight[at_word] = std::max(weight[at_word], w) + 0.15f * std::min(weight[at_word], w);
        }
        int best = 0;
        for (int i = 1; i < n; i++)
            if (weight[i] > weight[best])
                best = i;
        // Nothing known yet: the last word, or none sent (0xffff).
        if (!n)
            return 0xffff;
        if (weight[best] <= 0)
            return v.sure[kLast] ? v.word[kLast] : 0xffff;
        return words[best];
    }

    std::deque<Step> history_;
    uint64_t first_ = 0; // the number of the oldest step kept
    std::array<std::unordered_map<uint64_t, Seen>, kNumTables> table_;
    std::unordered_map<uint64_t, uint64_t> runs_;
    Start starts_[2];
    int their_still_ = 0;
    Score place_[kPlaces][kExperts][kSure];
    Score all_[kExperts][kSure];
    float hint_[kPlaces] = {}, hint_all_ = 0; // hints against the rest: right more often
    Rules rules_;
    // How much more often the experts were right than the rules.
    float experts_[kPlaces] = {}, experts_all_ = 0;
    const std::vector<Step> nothing_;
    const Step none_;
};

#endif  // VBAM_CORE_GBA_INTERNAL_LINKGUESS_H_
