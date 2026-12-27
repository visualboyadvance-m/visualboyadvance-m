#ifndef VBAM_CORE_GBA_INTERNAL_LINKNORMAL_H_
#define VBAM_CORE_GBA_INTERNAL_LINKNORMAL_H_

// Normal mode on the GBA's cable, for both the link protocol (gbaLink.cpp) and
// the rollback link (linkRollbackCable.cpp).
//
// The console with the internal clock sends a word of 8 or 32 bits to the next
// one, whose SI is its SO; what that one had in its own register, the word it
// got last if its game left it there, goes on to the one after it. Nothing
// comes back, as the first one's SI is grounded in the plug. So the master,
// player 1 here, does not wait for the others: it tells them of each transfer
// and its time, and they take it then. The games that are sent to consoles
// without a cartridge get the rest of their data this way.

#include <cstdint>

namespace link_normal {

// A transfer's kind: SIOCNT's clock speed (bit 1) and its length (bit 12, here
// bit 2).
constexpr uint8_t kFast = 2;
constexpr uint8_t k32Bits = 4;

inline uint8_t Mode(uint16_t siocnt)
{
    return (uint8_t)((siocnt & kFast) | ((siocnt >> 10) & k32Bits));
}

// How long it takes, in cycles.
inline int Ticks(uint8_t mode)
{
    return ((mode & k32Bits) ? 32 : 8) * ((mode & kFast) ? 8 : 64);
}

// Whether a write to SIOCNT starts one, with the internal clock: what the game
// writes, and what SIOCNT and RCNT have before it.
inline bool Starts(uint16_t value, uint16_t siocnt, uint16_t rcnt)
{
    return !(rcnt & 0x8000) && !(value & 0x2000) && (value & 0x81) == 0x81 && !(siocnt & 0x80);
}

// The word that a player gets in a transfer, from the master's and the two
// before it, the last first.
inline uint32_t Word(int player, uint32_t word, const uint32_t (&passed)[2])
{
    return player > 1 ? passed[player - 2] : word;
}

} // namespace link_normal

#endif // VBAM_CORE_GBA_INTERNAL_LINKNORMAL_H_
