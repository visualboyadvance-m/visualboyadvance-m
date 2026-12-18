#ifndef VBAM_CORE_TEST_TEST_EMULATORS_H_
#define VBAM_CORE_TEST_TEST_EMULATORS_H_

// The emulator objects a test runs its games in: one of each console, made
// on first use, with the host set by SetEmulatorHost().

class GB;
class GBA;

GB& CurrentGB();
GBA& CurrentGBA();

#endif  // VBAM_CORE_TEST_TEST_EMULATORS_H_
