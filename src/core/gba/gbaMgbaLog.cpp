#include "core/gba/gbaMgbaLog.h"

#include <cstdio>
#include <cstring>

// Live state.
static constexpr uint32_t kBufferBase = 0x04FFF600;
static constexpr uint32_t kBufferSize = 0x100;
static constexpr uint32_t kFlagsReg   = 0x04FFF700;
static constexpr uint32_t kEnableReg  = 0x04FFF780;

static constexpr uint16_t kEnableMagic   = 0xC0DE;
static constexpr uint16_t kEnabledStatus = 0x1DEA;



// mGBA log levels: 0 FATAL, 1 ERROR, 2 WARN, 3 INFO, 4 DEBUG.
const char* GBA::mgbaLogLevelName(uint16_t level) {
    switch (level & 0x7) {
    case 0: return "FATAL";
    case 1: return "ERROR";
    case 2: return "WARN";
    case 3: return "INFO";
    case 4: return "DEBUG";
    default: return "LOG";
    }
}

void GBA::mgbaLogPublish(uint16_t flags) {
    // Bit 0x100 is the publish trigger — required by the protocol.
    if (!(flags & 0x100))
        return;
    // The buffer is a C string; cap it at kBufferSize to be safe on
    // messages that forget the null terminator.
    mgbaLogBuffer[kBufferSize - 1] = '\0';
    fprintf(stderr, "[mGBA %s] %s\n", mgbaLogLevelName(flags), mgbaLogBuffer);
    fflush(stderr);
}


void GBA::mgbaLogReset() {
    mgbaLogEnabled = false;
    std::memset(mgbaLogBuffer, 0, sizeof(mgbaLogBuffer));
}

bool GBA::mgbaLogRead16(uint32_t address, uint16_t* out) {
    if (address == kEnableReg) {
        *out = mgbaLogEnabled ? kEnabledStatus : 0;
        return true;
    }
    return false;
}

bool GBA::mgbaLogWrite8(uint32_t address, uint8_t value) {
    if (address >= kBufferBase && address < kBufferBase + kBufferSize) {
        mgbaLogBuffer[address - kBufferBase] = static_cast<char>(value);
        return true;
    }
    // Byte writes to the flag/enable registers are rare but valid on real
    // hardware — treat the low byte as the low byte of the halfword and
    // accept the access to keep behavior consistent.
    if (address == kFlagsReg || address == kEnableReg) {
        return true;
    }
    if (address == kFlagsReg + 1 || address == kEnableReg + 1) {
        return true;
    }
    return false;
}

bool GBA::mgbaLogWrite16(uint32_t address, uint16_t value) {
    if (address >= kBufferBase && address < kBufferBase + kBufferSize) {
        mgbaLogBuffer[address - kBufferBase]     = static_cast<char>(value & 0xFF);
        mgbaLogBuffer[address - kBufferBase + 1] = static_cast<char>((value >> 8) & 0xFF);
        return true;
    }
    if (address == kFlagsReg) {
        if (mgbaLogEnabled)
            mgbaLogPublish(value);
        return true;
    }
    if (address == kEnableReg) {
        mgbaLogEnabled = (value == kEnableMagic);
        if (!mgbaLogEnabled) {
            // Any non-magic write clears the latch — matches mGBA.
            mgbaLogEnabled = false;
        }
        return true;
    }
    return false;
}

bool GBA::mgbaLogWrite32(uint32_t address, uint32_t value) {
    if (address >= kBufferBase && address < kBufferBase + kBufferSize) {
        mgbaLogBuffer[address - kBufferBase]     = static_cast<char>(value & 0xFF);
        mgbaLogBuffer[address - kBufferBase + 1] = static_cast<char>((value >> 8) & 0xFF);
        mgbaLogBuffer[address - kBufferBase + 2] = static_cast<char>((value >> 16) & 0xFF);
        mgbaLogBuffer[address - kBufferBase + 3] = static_cast<char>((value >> 24) & 0xFF);
        return true;
    }
    // 32-bit write that straddles the flag/enable registers: split into two
    // halfword writes so the side effects still fire on the correct half.
    if (address == kFlagsReg - 2 || address == kFlagsReg) {
        mgbaLogWrite16(address, static_cast<uint16_t>(value & 0xFFFF));
        mgbaLogWrite16(address + 2, static_cast<uint16_t>((value >> 16) & 0xFFFF));
        return true;
    }
    if (address == kEnableReg - 2 || address == kEnableReg) {
        mgbaLogWrite16(address, static_cast<uint16_t>(value & 0xFFFF));
        mgbaLogWrite16(address + 2, static_cast<uint16_t>((value >> 16) & 0xFFFF));
        return true;
    }
    return false;
}

