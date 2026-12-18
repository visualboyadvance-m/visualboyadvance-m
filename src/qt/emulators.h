#ifndef VBAM_QT_EMULATORS_H_
#define VBAM_QT_EMULATORS_H_

// The emulator objects the games run in: one of each console, made on first
// use and kept for the life of the program.

class GB;
class GBA;

GB& CurrentGB();
GBA& CurrentGBA();

#endif  // VBAM_QT_EMULATORS_H_
