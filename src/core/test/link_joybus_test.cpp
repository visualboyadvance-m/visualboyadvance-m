// The JOY bus link (LINK_GAMECUBE_DOLPHIN): a GBA running a few instructions
// of the test's own, linked to a stand-in for Dolphin, which connects the GBA
// to a GameCube game. As Dolphin does, it listens on two ports, sends its
// clock on one and commands on the other, and polls the GBA in between.
//
// What Dolphin does is in its Source/Core/Core/HW/SI/SI_DeviceGBA.cpp: with
// every command it sends how long it has run since the last, in cycles of the
// GBA. A command that is not answered it gives up on, after a second at most,
// and goes on to the next.

// First: on Windows it brings winsock2.h, which has to come before windows.h.
#include "../../../third_party/sfml/include/SFML/Network.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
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

Bytes Write(uint32_t word) // 1: JOYSTAT
{
    return { 0x15, (uint8_t)word, (uint8_t)(word >> 8), (uint8_t)(word >> 16), (uint8_t)(word >> 24) };
}

class Dolphin {
public:
    Dolphin(uint16_t port, uint16_t clock_port)
    {
        ok_ = data_listener_.listen(port, sf::IpAddress::LocalHost) == sf::Socket::Status::Done
            && clock_listener_.listen(clock_port, sf::IpAddress::LocalHost) == sf::Socket::Status::Done;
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

    // Whether it goes on polling the GBA when it has nothing to ask it.
    void SetPolling(bool polling) { polling_ = polling; }
    // How much later than the rest the last bytes of a command, and of the
    // time before it, are sent.
    void SetSplit(int milliseconds) { split_ = milliseconds; }
    // The time that the GBA gets with each command.
    void SetTicks(int ticks) { ticks_ = ticks; }
    int connections() const { return connections_; }

    // Sends the command once the one under way is answered.
    void Ask(const Bytes& command, size_t answer_size)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        command_ = command;
        answer_size_ = answer_size;
        answer_.clear();
        asked_ = true;
        wake_.notify_one();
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

    bool Send(sf::TcpSocket& socket, const uint8_t* data, size_t size)
    {
        const int split = split_;
        if (split && size > 1) {
            if (socket.send(data, size - 1) != sf::Socket::Status::Done)
                return false;
            sf::sleep(sf::milliseconds(split));
            data += size - 1;
            size = 1;
        }
        return socket.send(data, size) == sf::Socket::Status::Done;
    }

    bool Exchange(const Bytes& command, size_t size, Bytes* answer)
    {
        // Time for the GBA to run before it waits for more.
        const int t = ticks_;
        const uint8_t ticks[4] = { (uint8_t)(t >> 24), (uint8_t)(t >> 16), (uint8_t)(t >> 8), (uint8_t)t };
        if (!Send(clock_, ticks, sizeof(ticks)) || !Send(data_, command.data(), command.size()))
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

    // One GBA after another, as Dolphin does.
    void Run()
    {
        while (!stop_) {
            if (Accept(data_listener_, data_) && Accept(clock_listener_, clock_)) {
                connections_++;
                Serve();
            }
            data_.disconnect();
            clock_.disconnect();
        }
    }

    void Serve()
    {
        while (!stop_) {
            Bytes command = kStatus;
            size_t size = 3;
            bool asked;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                if (!polling_)
                    wake_.wait_for(lock, std::chrono::milliseconds(20), [this] { return asked_; });
                asked = asked_;
                if (asked) {
                    command = command_;
                    size = answer_size_;
                }
            }
            if (!asked && !polling_)
                continue;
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
    std::atomic<int> connections_{ 0 };
    std::atomic<bool> polling_{ true };
    std::atomic<int> split_{ 0 };
    std::atomic<int> ticks_{ kFrameTicks };
    bool ok_ = false;
    std::mutex mutex_;
    std::condition_variable wake_;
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
        if (NoCartridge()) {
            ASSERT_TRUE(gba_->CPULoadNoCartridge());
        } else {
            const std::vector<char> rom(0x400, 0);
            ASSERT_TRUE(gba_->CPULoadRomData(rom.data(), (int)rom.size()));
        }
        gba_->CPUInit("", false);
        gba_->CPUReset();

        // Not ports that the system picks: while Dolphin is closed, that gave
        // them to another of these tests, whose Dolphin this GBA then took.
        // Nor those of the other link tests, from 20000 on.
        std::random_device random;
        for (int i = 0; i < 100 && !(dolphin_ && dolphin_->ok()); i++) {
            const uint16_t port = (uint16_t)(10000 + random() % 5000 * 2);
            dolphin_.reset(new Dolphin(port, (uint16_t)(port + 1)));
        }
        ASSERT_TRUE(dolphin_->ok());
        port_ = dolphin_->port();
        clock_port_ = dolphin_->clock_port();
        ASSERT_TRUE(SetLinkServerHost("127.0.0.1"));
        SetJoyBusPorts(port_, clock_port_);
        ASSERT_EQ(InitLink(LINK_GAMECUBE_DOLPHIN, nullptr, gba_.get()), LINK_OK);

        if (NoCartridge())
            return;
        // r0: the registers from 0x100 on. strh r1, [r0, #0x34]: RCNT, the
        // JOY bus mode.
        gba_->reg[0].I = kIo;
        gba_->reg[1].I = 0xc000;
        RunCode({ 0xe1c013b4 });
    }

    void TearDown() override
    {
        if (dolphin_)
            dolphin_->Stop();
        CloseLink();
    }

    virtual bool NoCartridge() const { return false; }

    void Run(int ticks)
    {
        gba_->CPULoop(ticks);
        gba_->psoundTickfn();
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
        Run(kFrameTicks);
    }

    // The GBA's answer to the command; empty if there was none.
    Bytes Ask(const Bytes& command, size_t answer_size)
    {
        dolphin_->Ask(command, answer_size);
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        Bytes answer;
        while (!dolphin_->Answered(&answer) && std::chrono::steady_clock::now() < until)
            Run(1024);
        return answer;
    }

    // ldr r8, [r0, #offset]
    uint32_t ReadWord(uint32_t offset)
    {
        RunCode({ 0xe5908000 | offset });
        return gba_->reg[8].I;
    }

    uint32_t ReadHalfword(uint32_t offset) // ldrh r8, [r0, #offset]
    {
        RunCode({ 0xe1d080b0 | (offset & 0xf0) << 4 | (offset & 0xf) });
        return gba_->reg[8].I;
    }
    uint32_t ReadByte(uint32_t offset) // ldrb r8, [r0, #offset]
    {
        RunCode({ 0xe5d08000 | offset });
        return gba_->reg[8].I;
    }
    void WriteHalfword(uint32_t offset, uint16_t value) // strh r2, [r0, #offset]
    {
        gba_->reg[2].I = value;
        RunCode({ 0xe1c020b0 | (offset & 0xf0) << 4 | (offset & 0xf) });
    }
    void WriteWord(uint32_t offset, uint32_t value) // str r2, [r0, #offset]
    {
        gba_->reg[2].I = value;
        RunCode({ 0xe5802000 | offset });
    }
    bool SioInterrupt() const { return (gba_->IF & 0x80) != 0; }

    // Runs the GBA until it is so, for half a minute at most.
    template <typename Condition>
    bool RunUntil(Condition condition)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (!condition()) {
            if (std::chrono::steady_clock::now() > until)
                return false;
            Run(kFrameTicks / 10);
        }
        return true;
    }

    EmulatorHost host_;
    std::unique_ptr<GBA> gba_;
    std::unique_ptr<Dolphin> dolphin_;
    uint16_t port_ = 0, clock_port_ = 0;
};

constexpr uint32_t kJoyCnt = 0x40, kJoyRecv = 0x50, kJoyTrans = 0x54, kJoyStat = 0x58;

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

TEST_F(LinkJoyBusTest, ReceivesHalfwordsAndBytes)
{
    // A game may read the word in parts, which makes room too.
    EXPECT_EQ(Ask(Write(0x44332211), 1), (Bytes{ JOYSTAT_RECV }));
    EXPECT_EQ(ReadHalfword(kJoyRecv), 0x2211u);
    EXPECT_EQ(ReadHalfword(kJoyRecv + 2), 0x4433u);
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));

    EXPECT_EQ(Ask(Write(0x88776655), 1), (Bytes{ JOYSTAT_RECV }));
    for (uint32_t i = 0; i < 4; i++)
        EXPECT_EQ(ReadByte(kJoyRecv + i), 0x55u + 0x11 * i);
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, KeepsTheLastWordReceived)
{
    // The GameCube does not have to wait for the game to take a word.
    Ask(Write(0x11111111), 1);
    EXPECT_EQ(Ask(Write(0x22222222), 1), (Bytes{ JOYSTAT_RECV }));
    EXPECT_EQ(ReadWord(kJoyRecv), 0x22222222u);
}

TEST_F(LinkJoyBusTest, ShowsTheGeneralPurposeBits)
{
    // Bits 4 and 5 of JOYSTAT are the game's to say something with, and the
    // others are not.
    for (int bits : { 0x10, 0x20, 0x30, 0x00 }) {
        WriteHalfword(kJoyStat, (uint16_t)bits);
        EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, (uint8_t)bits }));
    }
    WriteHalfword(kJoyStat, 0xffff);
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x30 }));
    EXPECT_EQ(ReadHalfword(kJoyStat), 0x30u);
    // With them in it, the flags are still those of the words.
    WriteWord(kJoyTrans, 0x44332211);
    EXPECT_EQ(Ask(Write(1), 1), (Bytes{ 0x30 | JOYSTAT_SEND | JOYSTAT_RECV }));
    EXPECT_EQ(Ask(kRead, 5), (Bytes{ 0x11, 0x22, 0x33, 0x44, 0x30 | JOYSTAT_SEND | JOYSTAT_RECV }));
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x30 | JOYSTAT_RECV }));
}

TEST_F(LinkJoyBusTest, TellsTheGameWhatHappened)
{
    const struct {
        Bytes command;
        size_t size;
        uint32_t flag;
    } kCommands[] = {
        { kReset, 3, JOYCNT_RESET },
        { Write(1), 1, JOYCNT_RECV_COMPLETE },
        { kRead, 5, JOYCNT_SEND_COMPLETE },
    };
    for (const auto& c : kCommands) {
        SCOPED_TRACE((int)c.command[0]);
        Ask(c.command, c.size);
        EXPECT_EQ(ReadHalfword(kJoyCnt), c.flag);
        EXPECT_FALSE(SioInterrupt()) << "not asked for";
        // A bit is cleared by writing 1 to it, and only by that.
        WriteHalfword(kJoyCnt, 0);
        EXPECT_EQ(ReadHalfword(kJoyCnt), c.flag);
        WriteHalfword(kJoyCnt, (uint16_t)c.flag);
        EXPECT_EQ(ReadHalfword(kJoyCnt), 0u);

        WriteHalfword(kJoyCnt, JOYCNT_INT_ENABLE);
        Ask(c.command, c.size);
        EXPECT_TRUE(SioInterrupt());
        EXPECT_EQ(ReadHalfword(kJoyCnt), JOYCNT_INT_ENABLE | c.flag);
        // The interrupt can be turned off again.
        WriteHalfword(kJoyCnt, (uint16_t)c.flag);
        EXPECT_EQ(ReadHalfword(kJoyCnt), 0u);
        gba_->IF = 0;
        Ask(c.command, c.size);
        EXPECT_FALSE(SioInterrupt());
        WriteHalfword(kJoyCnt, 7);
    }

    // A poll is nothing the game hears of.
    WriteHalfword(kJoyCnt, JOYCNT_INT_ENABLE);
    Ask(kStatus, 3);
    EXPECT_FALSE(SioInterrupt());
    EXPECT_EQ(ReadHalfword(kJoyCnt), (uint32_t)JOYCNT_INT_ENABLE);
}

TEST_F(LinkJoyBusTest, IgnoresAnUnknownCommand)
{
    // Not answered, and the one after it is understood.
    dolphin_->SetPolling(false);
    EXPECT_EQ(Ask({ 0x40, 0x00 }, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, PutsACommandTogether)
{
    // TCP may bring the bytes one part after another.
    dolphin_->SetPolling(false);
    dolphin_->SetSplit(20);
    for (uint32_t word : { 0x44332211u, 0x00000000u, 0x14141414u, 0x15151515u }) {
        EXPECT_EQ(Ask(Write(word), 1), (Bytes{ JOYSTAT_RECV }));
        EXPECT_EQ(ReadWord(kJoyRecv), word);
    }
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, AnswersTheLastOfMoreCommands)
{
    // Dolphin has given up on the others: an answer to them would be taken
    // for one to the last.
    dolphin_->SetPolling(false);
    Bytes both = kStatus;
    const Bytes write = Write(0x44332211);
    both.insert(both.end(), write.begin(), write.end());
    EXPECT_EQ(Ask(both, 1), (Bytes{ JOYSTAT_RECV }));
    EXPECT_EQ(ReadWord(kJoyRecv), 0x44332211u);

    WriteWord(kJoyTrans, 0x44332211);
    both = Write(5);
    both.push_back(kRead[0]);
    EXPECT_EQ(Ask(both, 5), kWordSent);
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, DoesNotRunAheadOfDolphin)
{
    Ask(kStatus, 3);
    dolphin_->SetPolling(false);
    Ask(kStatus, 3);
    // Dolphin says nothing, as when it is paused. The GBA runs for the time it
    // has, a second at most, and waits then.
    auto frame = [&] {
        const auto start = std::chrono::steady_clock::now();
        Run(kFrameTicks);
        return std::chrono::steady_clock::now() - start;
    };
    // Before that it looks for a command every few frames, which takes as long.
    int frames = 0;
    for (int waits = 0; waits < 2 && frames < 100; frames++)
        waits = frame() < std::chrono::milliseconds(80) ? 0 : waits + 1;
    EXPECT_LT(frames, 100);
    // But the emulator goes on, or its window would hang.
    for (int i = 0; i < 3; i++) {
        const auto took = frame();
        EXPECT_GE(took, std::chrono::milliseconds(80));
        EXPECT_LT(took, std::chrono::seconds(5));
    }
    // And it hears Dolphin when that goes on.
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, 0x00 }));
}

TEST_F(LinkJoyBusTest, IsNotThereInAnotherMode)
{
    // RCNT: general purpose. Dolphin takes it for a GBA that was unplugged,
    // once the GameCube has had to do with the game on it.
    Ask(Write(1), 1);
    EXPECT_EQ(dolphin_->connections(), 1);
    WriteHalfword(0x34, 0x8000);
    dolphin_->Ask(kStatus, 3);
    Bytes answer;
    for (int i = 0; i < 100; i++)
        Run(kFrameTicks / 10);
    EXPECT_FALSE(dolphin_->Answered(&answer));
    EXPECT_EQ(dolphin_->connections(), 1);
    // And is there again as soon as the game goes back.
    WriteHalfword(0x34, 0xc000);
    ASSERT_TRUE(RunUntil([&] { return dolphin_->Answered(&answer); }));
    EXPECT_EQ(answer.size(), 3u);
    EXPECT_EQ(dolphin_->connections(), 2);
}

TEST_F(LinkJoyBusTest, ConnectsAgain)
{
    WriteWord(kJoyTrans, 0x44332211);
    EXPECT_EQ(Ask(kStatus, 3), (Bytes{ 0x00, 0x04, JOYSTAT_SEND }));
    // Dolphin is closed, and started again after some time.
    dolphin_.reset();
    for (int i = 0; i < 1500; i++)
        Run(kFrameTicks / 10);
    // The port may be taken for a moment, where a closed one is held on to.
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    do {
        dolphin_.reset(new Dolphin(port_, clock_port_));
        if (!dolphin_->ok())
            sf::sleep(sf::milliseconds(100));
    } while (!dolphin_->ok() && std::chrono::steady_clock::now() < until);
    if (!dolphin_->ok())
        GTEST_SKIP() << "another program has the port";
    EXPECT_EQ(Ask(kRead, 5), kWordSent);
}

namespace {

// The GameCube's side of starting a program on a GBA without a cartridge, as
// the library of its games does it (GBAJoyBoot).
class JoyBootTest : public LinkJoyBusTest {
protected:
    bool NoCartridge() const override { return true; }

    static uint32_t Word(const Bytes& b, size_t at = 0)
    {
        return b.size() < at + 4 ? 0 : b[at] | b[at + 1] << 8 | b[at + 2] << 16 | (uint32_t)b[at + 3] << 24;
    }
    uint8_t JoyStat(const Bytes& command = kStatus)
    {
        const Bytes answer = Ask(command, 3);
        return answer.size() == 3 ? answer[2] : 0xff;
    }
    uint8_t Send(uint32_t word)
    {
        const Bytes answer = Ask(Write(word), 1);
        return answer.size() == 1 ? answer[0] : 0xff;
    }

    // Until the GBA has been turned on.
    bool Ready()
    {
        return RunUntil([&] { return JoyStat() == 0x08; });
    }

    static Bytes Program(size_t size)
    {
        Bytes program(size);
        for (size_t i = 0; i < size; i++)
            program[i] = (uint8_t)(i * 7 + (i >> 8));
        // At 0xE0, where it is started on the JOY bus: with r0 at the
        // registers, the JOY bus mode, and its game code for the GameCube.
        const uint32_t code[] = {
            0xe10f7000, // mrs r7, cpsr
            0xe3a00301, // mov r0, #0x04000000
            0xe2800c01, // add r0, r0, #0x100
            0xe3a01903, // mov r1, #0xc000
            0xe1c013b4, // strh r1, [r0, #0x34]
            0xe3a06402, // mov r6, #0x02000000
            0xe59660ac, // ldr r6, [r6, #0xac]
            0xe5806054, // str r6, [r0, #0x54]
            0xeafffffe, // b .
        };
        for (size_t i = 0; i < sizeof(code) / 4; i++)
            for (int j = 0; j < 4; j++)
                program[0xe0 + i * 4 + j] = (uint8_t)(code[i] >> (j * 8));
        return program;
    }

    // The word that tells the GBA the size, with the colour (0 to 6) and speed
    // of the logo's palette, which has no meaning here.
    static uint32_t SizeWord(uint32_t size, uint32_t palette)
    {
        const uint32_t count = (size - 0x200) / 8;
        uint32_t w = (count & 0x7f) | (count & 0x3f80) << 1 | (count & 0x4000) << 2 | palette << 17 | 0x700000;
        w |= ((w + (w >> 8) + (w >> 16)) & 0xff) << 24;
        w |= 0x80808080;
        return w ^ ((w & 0x200) ? 0x6f646573 : 0x6177614b);
    }

    // Goes as far as sending the program and its CRC. False if the GBA did
    // not say what it has to.
    bool SendProgram(const Bytes& program, uint32_t palette, uint32_t spoil_crc = 0)
    {
        if (!Ready() || JoyStat(kReset) != 0x08 || JoyStat() != 0x18)
            return false;
        uint32_t key = Word(Ask(kRead, 5));
        for (int i = 0; i < 4; i++)
            if (!((key >> (i * 8)) & 0xff))
                return false;
        key ^= 0x6f646573;
        if (!(key & 0x8000))
            return false;

        // It has no time for anything else, and the GBA not much more than
        // what a word takes.
        dolphin_->SetPolling(false);
        dolphin_->SetTicks(4096);
        const uint32_t size = (uint32_t)program.size();
        Send(SizeWord(size, palette));
        uint32_t crc = 0x15a0;
        for (uint32_t at = 0; at <= size; at += 4) {
            uint32_t w = at < size ? Word(program, at) : ((crc & 0xffff) | size << 16) ^ spoil_crc;
            if (at >= 0xc0) {
                for (int i = 0; i < 32 && at < size; i++)
                    crc = (crc >> 1) ^ (((crc ^ (w >> i)) & 1) ? 0xa1c1 : 0);
                key = key * 0x6177614b + 1;
                w ^= key ^ (0u - (0x02000000 + at)) ^ 0x20796220;
            }
            // JOYSTAT is from before the GBA has looked at this word.
            const uint8_t want = (at & 4) ? 0x32 : 0x22;
            const uint8_t stat = Send(w);
            if (stat != want) {
                ADD_FAILURE() << "JOYSTAT " << (int)stat << " at " << at;
                return false;
            }
        }
        dolphin_->SetPolling(true);
        dolphin_->SetTicks(kFrameTicks);
        return true;
    }

    void ExpectStarted(const Bytes& program)
    {
        // Proof that the program is there.
        EXPECT_EQ(Ask(kRead, 5),
            [&] {
                Bytes b = Write(Word(program, 0x1f8) * Word(program, 0x1fc));
                b.erase(b.begin());
                b.push_back(JOYSTAT_SEND);
                return b;
            }());
        // The program runs, and says which it is.
        ASSERT_TRUE(RunUntil([&] { return JoyStat() == JOYSTAT_SEND; }));
        EXPECT_EQ(Word(Ask(kRead, 5)), Word(program, 0xac));
        EXPECT_EQ(gba_->reg[7].I, 0x1fu) << "system mode, with interrupts";
        // 1: started on the JOY bus.
        EXPECT_EQ(gba_->g_workRAM[0xc4], 1);
        for (size_t i = 0xc5; i < program.size(); i++)
            ASSERT_EQ(gba_->g_workRAM[i], program[i]) << i;
    }
};

}  // namespace

TEST_F(JoyBootTest, StartsAProgram)
{
    // The sizes there can be, from the least to the most.
    for (uint32_t size : { 0x200u, 0x208u, 0x1000u, 0x40000u }) {
        SCOPED_TRACE(size);
        const Bytes program = Program(size);
        ASSERT_TRUE(SendProgram(program, size % 7));
        ExpectStarted(program);
        gba_->CPUReset();
    }
}

TEST_F(JoyBootTest, WaitsWithoutDolphin)
{
    // The GBA is turned on first, and is none the worse for it.
    dolphin_->Stop();
    CloseLink();
    dolphin_.reset();
    ASSERT_EQ(InitLink(LINK_GAMECUBE_DOLPHIN, nullptr, gba_.get()), LINK_OK);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 60; i++)
        Run(kFrameTicks);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(20));

    dolphin_.reset(new Dolphin(port_, clock_port_));
    if (!dolphin_->ok())
        GTEST_SKIP() << "another program has the port";
    const Bytes program = Program(0x400);
    ASSERT_TRUE(SendProgram(program, 0));
    ExpectStarted(program);
}

TEST_F(JoyBootTest, StartsOver)
{
    const Bytes program = Program(0x400);
    // A program that came wrong is not started.
    ASSERT_TRUE(SendProgram(program, 0, 1));
    EXPECT_EQ(Ask(kRead, 5), (Bytes{ 0, 0, 0, 0, JOYSTAT_SEND }));
    EXPECT_EQ(gba_->reg[15].I >> 24, 0u) << "in the BIOS";
    // Nor is one that the GameCube gave up on, at any point.
    JoyStat(kReset);
    ASSERT_EQ(JoyStat(), 0x18);
    EXPECT_EQ(JoyStat(kReset), 0x18);
    ASSERT_EQ(JoyStat(), 0x08);
    ASSERT_EQ(JoyStat(kReset), 0x08);
    ASSERT_EQ(JoyStat(), 0x18);
    Ask(kRead, 5);
    // Left alone for some time, it does so by itself.
    ASSERT_TRUE(Ready());
    // Not a size.
    ASSERT_EQ(JoyStat(kReset), 0x08);
    ASSERT_EQ(JoyStat(), 0x18);
    Ask(kRead, 5);
    Send(0x12345678);
    ASSERT_TRUE(Ready());

    ASSERT_TRUE(SendProgram(program, 3));
    ExpectStarted(program);
}
