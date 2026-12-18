// Regression tests for the CGB bank indices taken from a save state.
//
// gbReadSaveState restores register_VBK and CurrentGB().register_SVBK as raw bytes and
// used them directly as bank numbers when rebuilding gbMemoryMap. The register
// write handlers mask them (VBK to 1 bit, SVBK to 3), but the save state path
// did not, so a crafted state pointed the map entries for 0x8000-0x9fff and
// 0xd000-0xdfff outside the VRAM/WRAM allocations. Every later CPU access
// through those ranges then read or wrote out of bounds.
//
// gbApplySaveStateBanks() is the code the loader runs; driving it directly
// keeps the test free of ROM and emulator setup.

#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "core/base/sizes.h"
#include "core/gb/gbGlobals.h"
#include "core/test/test_emulators.h"
#include "core/gb/gb.h"

// Defined in gb.cpp but not declared in gbGlobals.h.

namespace {

class GbBankSaveStateTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        saved_vram_ = CurrentGB().gbVram;
        saved_wram_ = CurrentGB().gbWram;

        vram_.assign(kGBVRamSize, 0);
        wram_.assign(kGBWRamSize, 0);

        CurrentGB().gbVram = vram_.data();
        CurrentGB().gbWram = wram_.data();
    }

    void TearDown() override
    {
        CurrentGB().gbVram = saved_vram_;
        CurrentGB().gbWram = saved_wram_;
    }

    // gbMemoryMap entries address 4 KiB pages, so a page is in bounds only if
    // both it and the following 0x1000 bytes lie inside the buffer.
    bool VramPageInBounds(int entry) const
    {
        const uint8_t* p = CurrentGB().gbMemoryMap[entry];
        return p >= vram_.data() && p + 0x1000 <= vram_.data() + vram_.size();
    }

    bool WramPageInBounds(int entry) const
    {
        const uint8_t* p = CurrentGB().gbMemoryMap[entry];
        return p >= wram_.data() && p + 0x1000 <= wram_.data() + wram_.size();
    }

    std::vector<uint8_t> vram_;
    std::vector<uint8_t> wram_;
    uint8_t* saved_vram_ = nullptr;
    uint8_t* saved_wram_ = nullptr;
};

// 0 and 1 are the only values the VBK register can hold, and both must keep
// selecting the bank they always did.
TEST_F(GbBankSaveStateTest, ValidVramBanksAreUnchanged)
{
    CurrentGB().register_SVBK = 1;

    CurrentGB().register_VBK = 0;
    CurrentGB().gbApplySaveStateBanks();
    EXPECT_EQ(CurrentGB().gbMemoryMap[0x08], vram_.data());
    EXPECT_EQ(CurrentGB().gbMemoryMap[0x09], vram_.data() + 0x1000);

    CurrentGB().register_VBK = 1;
    CurrentGB().gbApplySaveStateBanks();
    EXPECT_EQ(CurrentGB().gbMemoryMap[0x08], vram_.data() + 0x2000);
    EXPECT_EQ(CurrentGB().gbMemoryMap[0x09], vram_.data() + 0x3000);
}

// register_VBK = 2 puts the map entry exactly at the end of the 16 KiB
// buffer; 255 puts it roughly 2 MiB past it.
TEST_F(GbBankSaveStateTest, HostileVramBankStaysInsideVram)
{
    CurrentGB().register_SVBK = 1;

    for (int bank = 2; bank <= 255; bank++) {
        CurrentGB().register_VBK = static_cast<uint8_t>(bank);
        CurrentGB().gbApplySaveStateBanks();

        ASSERT_TRUE(VramPageInBounds(0x08))
            << "register_VBK=" << bank << " escaped gbVram at map entry 0x08";
        ASSERT_TRUE(VramPageInBounds(0x09))
            << "register_VBK=" << bank << " escaped gbVram at map entry 0x09";
    }
}

// The masked bank must match what the VBK register write handler would have
// produced for the same byte, so a state written by a correct emulator round
// trips unchanged.
TEST_F(GbBankSaveStateTest, VramBankMatchesRegisterWriteMasking)
{
    CurrentGB().register_SVBK = 1;

    for (int value = 0; value <= 255; value++) {
        CurrentGB().register_VBK = static_cast<uint8_t>(value);
        CurrentGB().gbApplySaveStateBanks();

        const int expected = value & 1;
        ASSERT_EQ(CurrentGB().gbMemoryMap[0x08], vram_.data() + expected * 0x2000)
            << "register_VBK=" << value;
    }
}

// SVBK holds 0-7, with 0 aliasing bank 1. All of those must keep selecting the
// page they always did.
TEST_F(GbBankSaveStateTest, ValidWramBanksAreUnchanged)
{
    CurrentGB().register_VBK = 0;

    CurrentGB().register_SVBK = 0;
    CurrentGB().gbApplySaveStateBanks();
    EXPECT_EQ(CurrentGB().gbMemoryMap[0x0d], wram_.data() + 0x1000) << "bank 0 aliases 1";

    for (int bank = 1; bank <= 7; bank++) {
        CurrentGB().register_SVBK = static_cast<uint8_t>(bank);
        CurrentGB().gbApplySaveStateBanks();
        ASSERT_EQ(CurrentGB().gbMemoryMap[0x0d], wram_.data() + bank * 0x1000)
            << "CurrentGB().register_SVBK=" << bank;
    }
}

// CurrentGB().register_SVBK = 8 puts the map entry exactly at the end of the 32 KiB
// buffer; the old code's only guard was the 0 alias, which does not help here.
TEST_F(GbBankSaveStateTest, HostileWramBankStaysInsideWram)
{
    CurrentGB().register_VBK = 0;

    for (int bank = 8; bank <= 255; bank++) {
        CurrentGB().register_SVBK = static_cast<uint8_t>(bank);
        CurrentGB().gbApplySaveStateBanks();

        ASSERT_TRUE(WramPageInBounds(0x0d))
            << "CurrentGB().register_SVBK=" << bank << " escaped gbWram";
    }
}

TEST_F(GbBankSaveStateTest, WramBankMatchesRegisterWriteMasking)
{
    CurrentGB().register_VBK = 0;

    for (int value = 0; value <= 255; value++) {
        CurrentGB().register_SVBK = static_cast<uint8_t>(value);
        CurrentGB().gbApplySaveStateBanks();

        int expected = value & 7;
        if (expected == 0)
            expected = 1;
        ASSERT_EQ(CurrentGB().gbMemoryMap[0x0d], wram_.data() + expected * 0x1000)
            << "CurrentGB().register_SVBK=" << value;
    }
}

}  // namespace
