#include "core/gba/gbaFlash.h"

#include <cstdio>
#include <cstring>

#include "core/base/file_util.h"
#include "core/base/port.h"
#include "core/gba/gba.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaRtc.h"
#include "core/gba/internal/gbaSram.h"







GBA::SaveDetection GBA::flashDetect(const int size) const {
    const uint32_t* p = (const uint32_t*)&g_rom[0];
    const uint32_t* end = (const uint32_t*)(&g_rom[0] + size);
    int detectedSaveType = 0;
    int flashSize = 0x10000;
    bool rtcFound = false;

    while (p < end) {
        uint32_t d = READ32LE(p);

        if (d == 0x52504545) {
            if (memcmp(p, "EEPROM_", 7) == 0) {
                if (detectedSaveType == 0 || detectedSaveType == 4)
                    detectedSaveType = 1;
            }
        } else if (d == 0x4D415253) {
            if (memcmp(p, "SRAM_", 5) == 0) {
                if (detectedSaveType == 0 || detectedSaveType == 1 || detectedSaveType == 4)
                    detectedSaveType = 2;
            }
        } else if (d == 0x53414C46) {
            if (memcmp(p, "FLASH1M_", 8) == 0) {
                if (detectedSaveType == 0) {
                    detectedSaveType = 3;
                    flashSize = 0x20000;
                }
            } else if (memcmp(p, "FLASH512_", 9) == 0) {
                if (detectedSaveType == 0) {
                    detectedSaveType = 3;
                    flashSize = 0x10000;
                }
            } else if (memcmp(p, "FLASH", 5) == 0) {
                if (detectedSaveType == 0) {
                    detectedSaveType = 4;
                    flashSize = 0x10000;
                }
            }
        } else if (d == 0x52494953) {
            if (memcmp(p, "SIIRTC_V", 8) == 0)
                rtcFound = true;
        }
        p++;
    }
    // if no matches found, then set it to NONE
    if (detectedSaveType == 0) {
        detectedSaveType = 5;
    }
    if (detectedSaveType == 4) {
        detectedSaveType = 3;
    }
    return { detectedSaveType, flashSize, rtcFound };
}

void GBA::flashDetectSaveType(const int size) {
    const SaveDetection found = flashDetect(size);
    rtcEnable(found.rtc);
    rtcEnableRumble(!found.rtc);
    // The frontends' choice, which CPUInit() takes: this answers them while
    // they load the game.
    coreOptions.saveType = found.save_type;
    flashSetSize(found.flash_size);
}

void GBA::flashInit()
{
    memset(flashSaveMemory, 0xff, sizeof(flashSaveMemory));
}

void GBA::flashReset()
{
    flashState = FLASH_READ_ARRAY;
    flashReadState = FLASH_READ_ARRAY;
    flashBank = 0;
}

void GBA::flashSetSize(int size)
{
    //  log("Setting flash size to %d\n", size);

    // Only the two real chip sizes are addressable. ROM detection never
    // produces anything else, but a save state can: pre-version-7 states feed
    // their stored g_flashSize straight back in here. Since g_flashSize is
    // later used as a memset length over flashSaveMemory, fall back to the
    // smaller chip rather than trusting the value.
    if (size != SIZE_FLASH512 && size != SIZE_FLASH1M)
        size = SIZE_FLASH512;

    if (size == SIZE_FLASH512) {
        flashDeviceID = 0x1b;
        flashManufacturerID = 0x32;
    } else {
        flashDeviceID = 0x13; //0x09;
        flashManufacturerID = 0x62; //0xc2;
    }
    // Added to make 64k saves compatible with 128k ones
    // (allow wrongfuly set 64k saves to work for Pokemon games)
    if ((size == SIZE_FLASH1M) && (g_flashSize == SIZE_FLASH512))
        memcpy((uint8_t*)(flashSaveMemory + SIZE_FLASH512), (uint8_t*)(flashSaveMemory), SIZE_FLASH512);
    g_flashSize = size;
}

uint8_t GBA::flashRead(uint32_t address)
{
    //  log("Reading %08x from %08x\n", address, reg[15].I);
    //  log("Current read state is %d\n", flashReadState);
    address &= 0xFFFF;

    switch (flashReadState) {
    case FLASH_READ_ARRAY:
        return flashSaveMemory[(flashBank << 16) + address];
    case FLASH_AUTOSELECT:
        switch (address & 0xFF) {
        case 0:
            // manufacturer ID
            return (uint8_t)flashManufacturerID;
        case 1:
            // device ID
            return (uint8_t)flashDeviceID;
        }
        break;
    case FLASH_ERASE_COMPLETE:
        flashState = FLASH_READ_ARRAY;
        flashReadState = FLASH_READ_ARRAY;
        return 0xFF;
    };
    return 0;
}

void GBA::flashSaveDecide(uint32_t address, uint8_t b)
{
    if (saveType == GBA_SAVE_EEPROM)
        return;

    if (cpuSramEnabled && cpuFlashEnabled) {
        if (address == 0x0e005555) {
            saveType = GBA_SAVE_FLASH;
            cpuSramEnabled = false;
            cpuSaveGameFunc = &GBA::flashWrite;
        } else {
            saveType = GBA_SAVE_SRAM;
            cpuFlashEnabled = false;
            cpuSaveGameFunc = &GBA::sramWrite;
        }

        log("%s emulation is enabled by writing to:  $%08x : %02x\n",
            cpuSramEnabled ? "SRAM" : "FLASH", address, b);
    }

    if (saveType == GBA_SAVE_NONE)
        return;

    (this->*cpuSaveGameFunc)(address, b);
}

void GBA::flashDelayedWrite(uint32_t address, uint8_t b)
{
    saveType = GBA_SAVE_FLASH;
    cpuSaveGameFunc = &GBA::flashWrite;
    flashWrite(address, b);
}

void GBA::flashWrite(uint32_t address, uint8_t b)
{
    //  log("Writing %02x at %08x\n", b, address);
    //  log("Current state is %d\n", flashState);
    address &= 0xFFFF;
    switch (flashState) {
    case FLASH_READ_ARRAY:
        if (address == 0x5555 && b == 0xAA)
            flashState = FLASH_CMD_1;
        break;
    case FLASH_CMD_1:
        if (address == 0x2AAA && b == 0x55)
            flashState = FLASH_CMD_2;
        else
            flashState = FLASH_READ_ARRAY;
        break;
    case FLASH_CMD_2:
        if (address == 0x5555) {
            if (b == 0x90) {
                flashState = FLASH_AUTOSELECT;
                flashReadState = FLASH_AUTOSELECT;
            } else if (b == 0x80) {
                flashState = FLASH_CMD_3;
            } else if (b == 0xF0) {
                flashState = FLASH_READ_ARRAY;
                flashReadState = FLASH_READ_ARRAY;
            } else if (b == 0xA0) {
                flashState = FLASH_PROGRAM;
            } else if (b == 0xB0 && g_flashSize == SIZE_FLASH1M) {
                flashState = FLASH_SETBANK;
            } else {
                flashState = FLASH_READ_ARRAY;
                flashReadState = FLASH_READ_ARRAY;
            }
        } else {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        }
        break;
    case FLASH_CMD_3:
        if (address == 0x5555 && b == 0xAA) {
            flashState = FLASH_CMD_4;
        } else {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        }
        break;
    case FLASH_CMD_4:
        if (address == 0x2AAA && b == 0x55) {
            flashState = FLASH_CMD_5;
        } else {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        }
        break;
    case FLASH_CMD_5:
        if (b == 0x30) {
            // SECTOR ERASE
            memset(&flashSaveMemory[(flashBank << 16) + (address & 0xF000)],
                0xff,
                0x1000);
            systemSaveUpdateCounter = SYSTEM_SAVE_UPDATED;
            flashReadState = FLASH_ERASE_COMPLETE;
        } else if (b == 0x10) {
            // CHIP ERASE
            memset(flashSaveMemory, 0xff, g_flashSize);
            systemSaveUpdateCounter = SYSTEM_SAVE_UPDATED;
            flashReadState = FLASH_ERASE_COMPLETE;
        } else {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        }
        break;
    case FLASH_AUTOSELECT:
        if (b == 0xF0) {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        } else if (address == 0x5555 && b == 0xAA)
            flashState = FLASH_CMD_1;
        else {
            flashState = FLASH_READ_ARRAY;
            flashReadState = FLASH_READ_ARRAY;
        }
        break;
    case FLASH_PROGRAM:
        flashSaveMemory[(flashBank << 16) + address] = b;
        systemSaveUpdateCounter = SYSTEM_SAVE_UPDATED;
        flashState = FLASH_READ_ARRAY;
        flashReadState = FLASH_READ_ARRAY;
        break;
    case FLASH_SETBANK:
        if (address == 0) {
            flashBank = (b & 1);
        }
        flashState = FLASH_READ_ARRAY;
        flashReadState = FLASH_READ_ARRAY;
        break;
    }
}


// Bring the state restored from a save state back into the range the flash
// hardware can actually produce.
//
// Everything in flashSaveData3 is a raw int off disk, but flashBank indexes
// flashSaveMemory in 64 KiB steps -- flashSaveMemory[(flashBank << 16) +
// address] on every flash read, write and sector erase. flashSaveMemory is
// 128 KiB, so any bank above 1 leaves the buffer, and a negative one indexes
// backwards out of it. The FLASH_SETBANK command handler masks the value to a
// single bit; do the same here.
void GBA::flashSanitizeSaveState()
{
    flashBank &= 1;

    // g_flashSize is the length of the CHIP ERASE memset over
    // flashSaveMemory, so a state claiming a size larger than the 128 KiB
    // buffer turns the first erase into a heap overflow of 0xff bytes. Only
    // the two real chip sizes exist; fall back to the smaller one. Erasing
    // less than the state intended is harmless next to writing past the end.
    if (g_flashSize != SIZE_FLASH512 && g_flashSize != SIZE_FLASH1M)
        g_flashSize = SIZE_FLASH512;
}

#ifdef __LIBRETRO__
void GBA::flashSaveGame(uint8_t*& data)
{
    utilWriteDataMem(data, flashSaveData3);
}

void GBA::flashReadGame(const uint8_t*& data)
{
    utilReadDataMem(data, flashSaveData3);
    flashSanitizeSaveState();
}

#else


void GBA::flashSaveGame(gzFile gzFile)
{
    utilWriteData(gzFile, flashSaveData3);
}

void GBA::flashReadGame(gzFile gzFile, int version)
{
    if (version < SAVE_GAME_VERSION_5)
        utilReadData(gzFile, flashSaveData);
    else if (version < SAVE_GAME_VERSION_7) {
        utilReadData(gzFile, flashSaveData2);
        flashBank = 0;
        flashSetSize(g_flashSize);
    } else {
        utilReadData(gzFile, flashSaveData3);
    }

    flashSanitizeSaveState();
}

void GBA::flashReadGameSkip(gzFile gzFile, int version)
{
    // skip the flash data in a save game
    if (version < SAVE_GAME_VERSION_5)
        utilReadDataSkip(gzFile, flashSaveData);
    else if (version < SAVE_GAME_VERSION_7) {
        utilReadDataSkip(gzFile, flashSaveData2);
    } else {
        utilReadDataSkip(gzFile, flashSaveData3);
    }
}
#endif
