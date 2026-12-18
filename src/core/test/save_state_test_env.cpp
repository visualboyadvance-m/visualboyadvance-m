// Embedder-provided globals for the save state test executable.
//
// vbam-core declares `coreOptions` but leaves it to whoever links the library
// to instantiate it (see core/base/system.h). The other test runners each
// define their own; the save state tests share this one so the definition
// lives in exactly one translation unit of the executable.

#include "core/base/system.h"

struct CoreOptions coreOptions;

// The emulator objects (test_emulators.h), with the host fake_core.cpp sets.
#include "core/gb/gb.h"
#include "core/gba/gba.h"
#include "core/test/test_emulators.h"

GB& CurrentGB()
{
    static GB* gb = new GB();
    return *gb;
}

GBA& CurrentGBA()
{
    static GBA* gba = new GBA();
    return *gba;
}
