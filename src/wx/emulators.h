#ifndef VBAM_WX_EMULATORS_H_
#define VBAM_WX_EMULATORS_H_

// The emulator objects the games run in: one of each console, made on first
// use and kept for the life of the program.

#include <cstdint>

class GB;
class GBA;

GB& CurrentGB();
GBA& CurrentGBA();

// The picture of the game loaded (Emulator::g_pix of the panel's emulator),
// or null with none.
uint8_t*& ActivePix();

// Its battery save's countdown (Emulator::systemSaveUpdateCounter).
int& ActiveSaveUpdateCounter();

#endif  // VBAM_WX_EMULATORS_H_
