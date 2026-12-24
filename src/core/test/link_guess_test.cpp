// The rollback link's guesses at the other side's words (LinkGuess,
// doc/link-rollback.md) over the recorded sessions (*.linktrace.gz), with
// the words of the last frames not known yet: as over a link. The bounds are
// a little over what it does, so that a change for the worse shows.

#include "core/gba/internal/linkGuess.h"

#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

constexpr int64_t kFrame = 280896;

struct Word {
    int64_t time;
    uint16_t mine, theirs;
};

// The transfers of the master's trace: "C <ticks since> <siocnt> <words>".
std::vector<Word> Load(const std::string& name)
{
    std::vector<Word> words;
    gzFile f = gzopen((LINK_TRACES + name + "_p0.linktrace.gz").c_str(), "rb");
    if (!f)
        return words;
    char line[256];
    int64_t time = 0;
    while (gzgets(f, line, sizeof line)) {
        long long d;
        unsigned siocnt, m0, m1;
        if (line[0] == '#' || sscanf(line + 1, "%lld", &d) != 1)
            continue;
        time += d;
        if (line[0] == 'C' && sscanf(line + 1, "%lld %x %x %x", &d, &siocnt, &m0, &m1) == 4)
            words.push_back({ time, (uint16_t)m0, (uint16_t)m1 });
    }
    gzclose(f);
    return words;
}

// The share of the words guessed wrong, in percent, each known only
// `frames` after its transfer.
double Wrong(const std::vector<Word>& words, int frames)
{
    LinkGuess guess;
    std::vector<LinkGuess::Step> pending;
    std::vector<LinkGuess::Votes> votes(words.size());
    LinkGuess::Step last;
    size_t final = 0, wrong = 0;
    for (size_t n = 0; n < words.size(); n++) {
        while (final < n && words[final].time + frames * kFrame < words[n].time) {
            LinkGuess::Step step = pending.front();
            pending.erase(pending.begin());
            step.theirs = words[final].theirs;
            guess.Final(step, &votes[final]);
            final++;
        }
        LinkGuess::Step step = LinkGuess::Next(last, words[n].time, words[n].mine);
        step.theirs = guess.Guess(pending, step, &votes[n]);
        wrong += step.theirs != words[n].theirs;
        pending.push_back(step);
        last = step;
    }
    return 100.0 * (double)wrong / (double)words.size();
}

struct Session {
    const char* name;
    double wrong_at_3, wrong_at_8; // percent, at most
};

class LinkGuessTest : public ::testing::TestWithParam<Session> {};

TEST_P(LinkGuessTest, GuessesRecordedSessions)
{
    const std::vector<Word> words = Load(GetParam().name);
    ASSERT_GT(words.size(), 1000u);
    const double at_3 = Wrong(words, 3), at_8 = Wrong(words, 8);
    printf("%s: %.2f%% of %zu words wrong 3 frames on, %.2f%% 8 frames on\n", GetParam().name, at_3,
        words.size(), at_8);
    EXPECT_LT(at_3, GetParam().wrong_at_3);
    EXPECT_LT(at_8, GetParam().wrong_at_8);
}

INSTANTIATE_TEST_SUITE_P(Sessions, LinkGuessTest,
    ::testing::Values(Session{ "emerald_trade", 1.7, 2.0 }, Session{ "emerald_battle", 5.2, 5.6 },
        Session{ "advancewars_versus", 8.8, 12.5 }, Session{ "ffta_trade", 25, 26 }),
    [](const ::testing::TestParamInfo<Session>& info) { return std::string(info.param.name); });

}  // namespace
