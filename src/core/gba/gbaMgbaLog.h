#ifndef VBAM_CORE_GBA_GBAMGBALOG_H_
#define VBAM_CORE_GBA_GBAMGBALOG_H_

#include <cstdint>

#include "core/gba/gba.h"

// mGBA's debug-console MMIO protocol. Homebrew writes a message to a string
// buffer then writes a flag register to publish it — the emulator prints the
// buffered string. This matches the protocol exposed by mGBA so that code
// built against mgba.h (and compatible homebrew) works on VBA-M.
//
// Memory map (all addresses in the I/O region, hence the REGION_IO dispatcher
// in gbaInline.h must forward writes to these addresses here):
//   0x04FFF600..0x04FFF6FF  — 256-byte message buffer (bytes, halfwords,
//                             words all accepted)
//   0x04FFF700              — trigger register. Writing a value with the
//                             0x100 bit set publishes the buffered string
//                             at log level (value & 0x7)
//   0x04FFF780              — enable register. Write 0xC0DE to enable;
//                             reads return 0x1DEA while enabled, 0 otherwise.
//                             Writing 0 disables.

// Region test — cheap check used by the inline memory dispatchers.
inline bool GBA::mgbaLogIsRange(uint32_t address) {
    return address >= 0x04FFF600u && address <= 0x04FFF781u;
}

#endif // VBAM_CORE_GBA_GBAMGBALOG_H_
