// The built-in BIOS: that its calls do what the GBA's own BIOS does, for what
// the mGBA suite does not look at. The values are the real one's: with
// VBAM_TEST_GBA_BIOS set to a BIOS file the same tests run on that.

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "core/base/port.h"
#include "core/base/system.h"
#include "core/gba/gba.h"

struct CoreOptions coreOptions;

namespace {

constexpr uint32_t kCode = 0x03000100;
constexpr uint32_t kDriver = 0x02020000; // the sound driver's state
constexpr uint32_t kWave = 0x02030000;

class GbaBiosTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        gba_.reset(new GBA(&host_));
        std::vector<char> rom(0x400, 0);
        const uint32_t loop = 0xeafffffe; // b .
        for (int i = 0; i < 4; i++)
            rom[i] = (char)(loop >> (i * 8));
        ASSERT_TRUE(gba_->CPULoadRomData(rom.data(), (int)rom.size()));
        const char* bios = std::getenv("VBAM_TEST_GBA_BIOS");
        coreOptions.skipBios = true;
        gba_->CPUInit(bios ? bios : "", bios != nullptr);
        ASSERT_EQ(coreOptions.useBios != 0, bios != nullptr);
        gba_->CPUReset();
    }

    uint8_t* At(uint32_t address)
    {
        switch (address >> 24) {
        case 2: return &gba_->g_workRAM[address & 0x3ffff];
        case 3: return &gba_->g_internalRAM[address & 0x7fff];
        default: return &gba_->g_ioMem[address & 0x3ff];
        }
    }
    void Write8(uint32_t address, uint32_t value) { *At(address) = (uint8_t)value; }
    void Write16(uint32_t address, uint32_t value) { WRITE16LE((uint16_t*)At(address), (uint16_t)value); }
    void Write32(uint32_t address, uint32_t value) { WRITE32LE((uint32_t*)At(address), value); }
    uint32_t Read8(uint32_t address) { return *At(address); }
    uint32_t Read16(uint32_t address) { return READ16LE((uint16_t*)At(address)); }
    uint32_t Read32(uint32_t address) { return READ32LE((uint32_t*)At(address)); }

    // Makes the call from Thumb code. False if it does not return.
    bool Call(uint8_t number, uint32_t r0 = 0, uint32_t r1 = 0, uint32_t r2 = 0)
    {
        const uint16_t code[] = { (uint16_t)(0xdf00 | number), 0x46c0, 0xe7fe }; // swi; nop; b .
        for (uint32_t i = 0; i < 3; i++)
            Write16(kCode + i * 2, code[i]);
        gba_->reg[0].I = r0;
        gba_->reg[1].I = r1;
        gba_->reg[2].I = r2;
        gba_->armState = false;
        gba_->armNextPC = kCode;
        gba_->reg[15].I = kCode + 2;
        gba_->cpuPrefetch[0] = code[0];
        gba_->cpuPrefetch[1] = code[1];
        for (int i = 0; i < 1000; i++) {
            gba_->CPULoop(1000);
            if (gba_->armNextPC == kCode + 4 || gba_->armNextPC == kCode + 6)
                return true;
        }
        return false;
    }
    uint32_t r(int n) const { return gba_->reg[n].I; }

    // The same numbers every time.
    uint32_t Random()
    {
        random_ = random_ * 1664525u + 1013904223u;
        return random_ >> 13;
    }

    EmulatorHost host_;
    std::unique_ptr<GBA> gba_;
    uint32_t random_ = 1;
};

} // namespace

TEST_F(GbaBiosTest, SoftResetClearsTheRegisters)
{
    // To the program in EWRAM: mrs r10, cpsr; b .
    Write32(0x02000000, 0xe10fa000);
    Write32(0x02000004, 0xeafffffe);
    Write8(0x03007ffa, 1);
    for (int i = 0; i < 13; i++)
        gba_->reg[i].I = 0x1111 * i;
    EXPECT_FALSE(Call(0x00, 1, 2, 3));
    EXPECT_EQ(r(15) >> 24, 2u);
    EXPECT_EQ(r(10), 0x1fu) << "system mode, with interrupts";
    EXPECT_EQ(r(13), 0x03007f00u);
    EXPECT_EQ(r(14), 0x02000000u);
    for (int i = 0; i < 13; i++) {
        if (i != 10) {
            EXPECT_EQ(r(i), 0u) << i;
        }
    }
    EXPECT_EQ(Read8(0x03007ffa), 0u);
}

TEST_F(GbaBiosTest, HardResetStartsTheCartridge)
{
    if (coreOptions.useBios)
        GTEST_SKIP() << "shows the logo first";
    Write32(0x02000000, 0x12345678);
    Write8(0x03007ffa, 1);
    EXPECT_FALSE(Call(0x26));
    EXPECT_EQ(r(15) >> 24, 8u);
    EXPECT_EQ(Read32(0x02000000), 0u);
}

TEST_F(GbaBiosTest, CustomHaltWaitsForAnInterrupt)
{
    Write16(0x04000200, 1);
    gba_->IE = 0x40; // timer 3, which is off
    EXPECT_FALSE(Call(0x27, 0, 0, 0));
}

TEST_F(GbaBiosTest, CpuFastSetFillsWithARotatedWord)
{
    Write32(0x02001000, 0x44332211);
    const uint32_t kExpected[] = { 0x44332211, 0x11443322, 0x22114433, 0x33221144 };
    for (uint32_t i = 0; i < 4; i++) {
        ASSERT_TRUE(Call(0x0c, 0x02001000 + i, 0x02002000, (1 << 24) | 8));
        for (uint32_t at = 0; at < 32; at += 4)
            EXPECT_EQ(Read32(0x02002000 + at), kExpected[i]) << i;
    }
}

TEST_F(GbaBiosTest, MidiKey2Freq)
{
    const struct {
        uint32_t freq, key, fine, result;
    } kNotes[] = {
        // clang-format off
        { 0x01000000, 60, 0, 0x00004000 },
        { 0x01000000, 60, 128, 0x000041e7 },
        { 0x00d1a600, 69, 17, 0x0000587e },
        { 0x03ffffff, 120, 255, 0x0021e537 },
        { 0x01234567, 0, 0, 0x00000246 },
        { 0x02000000, 177, 200, 0x01c28a35 },
        { 0x02000000, 178, 255, 0x01e3285e },
        { 0x02000000, 200, 3, 0x01e3285e },
        { 0x005622e0, 37, 99, 0x000005d5 },
        // clang-format on
    };
    for (const auto& n : kNotes) {
        Write32(0x02001004, n.freq);
        ASSERT_TRUE(Call(0x1f, 0x02001000, n.key, n.fine));
        EXPECT_EQ(r(0), n.result) << n.freq << ", " << n.key << ", " << n.fine;
    }
}

TEST_F(GbaBiosTest, SoundBias)
{
    Write16(0x04000088, 0xc200);
    ASSERT_TRUE(Call(0x19, 0));
    EXPECT_EQ(Read16(0x04000088), 0xc000u);
    ASSERT_TRUE(Call(0x19, 1));
    EXPECT_EQ(Read16(0x04000088), 0xc200u);
}

TEST_F(GbaBiosTest, SoundDriverSetUp)
{
    ASSERT_TRUE(Call(0x1a, kDriver));
    EXPECT_EQ(Read32(0x03007ff0), kDriver);
    EXPECT_EQ(Read32(kDriver), 0x68736d53u);
    EXPECT_EQ(Read32(0x040000bc), kDriver + 0x350);
    EXPECT_EQ(Read32(0x040000c8), kDriver + 0x350 + 0x630) << "the other channel's buffer";
    EXPECT_EQ(Read16(0x040000c6), 0xb600u);
    EXPECT_EQ(Read16(0x040000d2), 0xb600u);

    // Each frequency: the samples in a frame.
    const uint32_t kSamples[] = { 96, 132, 176, 224, 264, 304, 352, 448, 528, 608, 672, 704 };
    for (uint32_t i = 0; i < 12; i++) {
        ASSERT_TRUE(Call(0x1b, (i + 1) << 16));
        EXPECT_EQ(Read32(kDriver + 0x10), kSamples[i]);
        EXPECT_EQ(Read8(kDriver + 0x0b), 0x630 / kSamples[i]);
    }

    // The reverb, the channels, the volume and the resolution.
    ASSERT_TRUE(Call(0x1b, 0x00903b85));
    EXPECT_EQ(Read8(kDriver + 5), 0x05u);
    EXPECT_EQ(Read8(kDriver + 6), 0x0bu);
    EXPECT_EQ(Read8(kDriver + 7), 0x03u);
    EXPECT_EQ(Read16(0x04000088) & 0xc000, 0x4000u);

    ASSERT_TRUE(Call(0x28));
    EXPECT_EQ(Read16(0x040000c6) & 0x8000, 0u);
    ASSERT_TRUE(Call(0x29));
    EXPECT_EQ(Read16(0x040000c6), 0xb600u);
    EXPECT_EQ(Read16(0x040000d2), 0xb600u);
}

TEST_F(GbaBiosTest, SoundDriverMixes)
{
    // Channels in every state there is, on a wave with or without a loop: the
    // driver's state and its buffers after each of some frames.
    const uint32_t kExpected[] = {
        // clang-format off
        0x5fd0e944, 0x64ceec62, 0xa78b7160, 0x9f98e5c2,
        0x52f65f43, 0xa06b353a, 0x4ddbf1fe, 0x6cd6ded9,
        0x048b3505, 0xb41f82a0, 0x9e915e9d, 0x3c55c60e,
        // clang-format on
    };
    const uint8_t kStates[] = { 0x80, 0x80, 0x03, 0x02, 0x01, 0x43, 0x41, 0x05, 0x44, 0xc0, 0x00 };
    int frame = 0;
    for (uint32_t loop = 0; loop < 2; loop++) {
        ASSERT_TRUE(Call(0x1a, kDriver));
        Write32(kWave, loop ? 0x40000000 : 0);
        Write32(kWave + 8, 100);
        Write32(kWave + 12, 700);
        for (uint32_t i = 0; i < 704; i++)
            Write8(kWave + 16 + i, Random());
        Write8(kDriver + 5, loop ? 0x35 : 0); // reverb
        Write8(kDriver + 6, 12);
        Write8(kDriver + 7, 9);
        for (uint32_t ch = 0; ch < 12; ch++) {
            const uint32_t at = kDriver + 0x50 + ch * 0x40;
            for (uint32_t i = 0; i < 0x18; i++)
                Write8(at + i, Random());
            uint8_t state = kStates[ch % sizeof(kStates)];
            if (loop && state && !(state & 0x80))
                state |= 0x10;
            Write8(at, state);
            Write8(at + 1, ch % 4 == 3 ? 8 : 0); // at a fixed pitch
            Write32(at + 0x18, 700 - ch * 50);
            Write32(at + 0x1c, ch * 1000);
            Write32(at + 0x20, 2000 + Random() % 40000);
            Write32(at + 0x24, kWave);
            Write32(at + 0x28, kWave + 16 + ch * 50);
        }
        for (uint32_t i = 0; i < 6; i++, frame++) {
            Write8(kDriver + 4, 7 - i); // which frame of the buffer
            ASSERT_TRUE(Call(0x1c));
            uint32_t sum = 2166136261u;
            for (uint32_t at = 0; at < 0x350 + 2 * 0x630; at++)
                sum = (sum ^ Read8(kDriver + at)) * 16777619u;
            EXPECT_EQ(sum, kExpected[frame]) << "frame " << frame;
        }
    }
}
