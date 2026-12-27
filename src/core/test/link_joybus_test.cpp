// The JOY bus link (LINK_GAMECUBE_DOLPHIN): a GBA running a few instructions
// of the test's own, linked to a stand-in for Dolphin, which connects the GBA
// to a GameCube game. As Dolphin does, it listens on two ports, sends its
// clock on one and commands on the other, and polls the GBA in between.

// First: on Windows it brings winsock2.h, which has to come before windows.h.
#include "../../../third_party/sfml/include/SFML/Network.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/base/port.h"
#include "core/base/system.h"
#include "core/gba/gba.h"
#include "core/gba/gbaLink.h"

struct CoreOptions coreOptions;

namespace {

constexpr int kFrameTicks = 280896;
constexpr uint32_t kCode = 0x02001000;
constexpr uint32_t kIo = 0x04000100;

using Bytes = std::vector<uint8_t>;

// What the GameCube can say on the JOY bus, and how much the GBA answers.
const Bytes kReset = { 0xff }; // 3 bytes: the GBA's id, JOYSTAT
const Bytes kStatus = { 0x00 }; // the same
const Bytes kRead = { 0x14 }; // 5: the word in JOY_TRANS, JOYSTAT

class Dolphin {
public:
    Dolphin()
    {
        ok_ = data_listener_.listen(sf::Socket::AnyPort, sf::IpAddress::LocalHost) == sf::Socket::Status::Done
            && clock_listener_.listen(sf::Socket::AnyPort, sf::IpAddress::LocalHost) == sf::Socket::Status::Done;
        if (ok_)
            thread_ = std::thread([this] { Run(); });
    }
    ~Dolphin() { Stop(); }

    void Stop()
    {
        stop_ = true;
        if (thread_.joinable())
            thread_.join();
    }

    bool ok() const { return ok_; }
    uint16_t port() const { return data_listener_.getLocalPort(); }
    uint16_t clock_port() const { return clock_listener_.getLocalPort(); }

    // Sends the command once the one under way is answered.
    void Ask(const Bytes& command, size_t answer_size)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        command_ = command;
        answer_size_ = answer_size;
        answer_.clear();
        asked_ = true;
    }
    bool Answered(Bytes* answer)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (asked_)
            return false;
        *answer = answer_;
        return true;
    }

private:
    bool Accept(sf::TcpListener& listener, sf::TcpSocket& socket)
    {
        sf::SocketSelector selector;
        selector.add(listener);
        while (!stop_) {
            if (selector.wait(sf::milliseconds(20)))
                return listener.accept(socket) == sf::Socket::Status::Done;
        }
        return false;
    }

    bool Exchange(const Bytes& command, size_t size, Bytes* answer)
    {
        // Time for the GBA to run, a frame's, before it waits for more.
        const uint8_t ticks[4] = { 0, kFrameTicks >> 16, (kFrameTicks >> 8) & 0xff, kFrameTicks & 0xff };
        if (clock_.send(ticks, sizeof(ticks)) != sf::Socket::Status::Done
            || data_.send(command.data(), command.size()) != sf::Socket::Status::Done)
            return false;
        sf::SocketSelector selector;
        selector.add(data_);
        while (answer->size() < size) {
            if (stop_)
                return false;
            if (!selector.wait(sf::milliseconds(20)))
                continue;
            uint8_t bytes[8];
            size_t n = 0;
            if (data_.receive(bytes, size - answer->size(), n) != sf::Socket::Status::Done)
                return false;
            answer->insert(answer->end(), bytes, bytes + n);
        }
        return true;
    }

    void Run()
    {
        if (!Accept(data_listener_, data_) || !Accept(clock_listener_, clock_))
            return;
        while (!stop_) {
            Bytes command = kStatus;
            size_t size = 3;
            bool asked;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                asked = asked_;
                if (asked) {
                    command = command_;
                    size = answer_size_;
                }
            }
            Bytes answer;
            if (!Exchange(command, size, &answer))
                return;
            if (asked) {
                std::lock_guard<std::mutex> lock(mutex_);
                answer_ = answer;
                asked_ = false;
            }
        }
    }

    sf::TcpListener data_listener_, clock_listener_;
    sf::TcpSocket data_, clock_;
    std::atomic<bool> stop_{ false };
    bool ok_ = false;
    std::mutex mutex_;
    Bytes command_, answer_;
    size_t answer_size_ = 0;
    bool asked_ = false;
    std::thread thread_;
};

class LinkJoyBusTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        gba_.reset(new GBA(&host_));
        const std::vector<char> rom(0x400, 0);
        ASSERT_TRUE(gba_->CPULoadRomData(rom.data(), (int)rom.size()));
        gba_->CPUInit("", false);
        gba_->CPUReset();

        ASSERT_TRUE(dolphin_.ok());
        ASSERT_TRUE(SetLinkServerHost("127.0.0.1"));
        SetJoyBusPorts(dolphin_.port(), dolphin_.clock_port());
        ASSERT_EQ(InitLink(LINK_GAMECUBE_DOLPHIN, nullptr, gba_.get()), LINK_OK);

        // r0: the registers from 0x100 on. strh r1, [r0, #0x34]: RCNT, the
        // JOY bus mode.
        gba_->reg[0].I = kIo;
        gba_->reg[1].I = 0xc000;
        RunCode({ 0xe1c013b4 });
    }

    void TearDown() override
    {
        dolphin_.Stop();
        CloseLink();
    }

    // Runs the ARM instructions, and then nothing (b .) for a frame.
    void RunCode(std::vector<uint32_t> code)
    {
        code.push_back(0xeafffffe);
        for (size_t i = 0; i < code.size(); i++)
            WRITE32LE(((uint32_t*)&gba_->g_workRAM[(kCode & 0x3ffff) + i * 4]), code[i]);
        gba_->armState = true;
        gba_->armNextPC = kCode;
        gba_->reg[15].I = kCode + 4;
        gba_->cpuPrefetch[0] = code[0];
        gba_->cpuPrefetch[1] = code[1];
        gba_->CPULoop(kFrameTicks);
    }

    // The GBA's answer to the command; empty if there was none.
    Bytes Ask(const Bytes& command, size_t answer_size)
    {
        dolphin_.Ask(command, answer_size);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        Bytes answer;
        while (!dolphin_.Answered(&answer) && std::chrono::steady_clock::now() < until)
            gba_->CPULoop(kFrameTicks / 10);
        return answer;
    }

    // ldr r8, [r0, #offset]
    uint32_t ReadWord(uint32_t offset)
    {
        RunCode({ 0xe5908000 | offset });
        return gba_->reg[8].I;
    }

    EmulatorHost host_;
    std::unique_ptr<GBA> gba_;
    Dolphin dolphin_;
};

const Bytes kWordSent = { 0x11, 0x22, 0x33, 0x44, JOYSTAT_SEND };

} // namespace

TEST_F(LinkJoyBusTest, TellsWhatItIs)
{
    EXPECT_EQ(Ask(kReset, 3), (Bytes{ 0x00, 0x04, 0x00 }));
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, SendsAWord)
{
    gba_->reg[2].I = 0x44332211;
    RunCode({ 0xe5802054 }); // str r2, [r0, #0x54]
    EXPECT_EQ(Ask(kRead, 5), kWordSent);
    // The word is still there, and no longer new.
    EXPECT_EQ(Ask(kRead, 5), (Bytes{ 0x11, 0x22, 0x33, 0x44, 0x00 }));
    // The game does not see it.
    EXPECT_EQ(ReadWord(0x54), 0u);
}

TEST_F(LinkJoyBusTest, SendsHalfwords)
{
    gba_->reg[2].I = 0x2211;
    gba_->reg[3].I = 0x4433;
    RunCode({ 0xe1c025b4, 0xe1c035b6 }); // strh r2, [r0, #0x54]; strh r3, [r0, #0x56]
    EXPECT_EQ(Ask(kRead, 5), kWordSent);
}

TEST_F(LinkJoyBusTest, SendsBytes)
{
    for (int i = 0; i < 4; i++)
        gba_->reg[2 + i].I = 0x11 * (i + 1);
    // strb r2, [r0, #0x54] to strb r5, [r0, #0x57]
    RunCode({ 0xe5c02054, 0xe5c03055, 0xe5c04056, 0xe5c05057 });
    EXPECT_EQ(Ask(kRead, 5), kWordSent);

    // One byte leaves the others as they were.
    gba_->reg[2].I = 0xaa;
    RunCode({ 0xe5c02056 });
    EXPECT_EQ(Ask(kRead, 5), (Bytes{ 0x11, 0x22, 0xaa, 0x44, JOYSTAT_SEND }));
}

TEST_F(LinkJoyBusTest, ReceivesAWord)
{
    // WRITE and the word: answered with JOYSTAT.
    EXPECT_EQ(Ask({ 0x15, 0x11, 0x22, 0x33, 0x44 }, 1), (Bytes{ JOYSTAT_RECV }));
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, JOYSTAT_RECV }));
    EXPECT_EQ(ReadWord(0x50), 0x44332211u);
    // Read: there is room for the next.
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}
