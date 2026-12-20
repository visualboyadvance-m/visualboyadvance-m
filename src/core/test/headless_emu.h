// What the headless dumpers share (frame_dump, audio_dump): the globals a
// frontend defines, a host that presses scripted buttons and takes the
// sound, the emulators, loading a ROM the way the frontends do, and running
// one frame. Include it in one source file of a program.
//
// A Game Boy ROM runs without a boot ROM and with the SGB border off.

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "core/base/file_util.h"
#include "core/base/sizes.h"
#include "core/base/sound_driver.h"
#include "core/base/system.h"
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gb/gbSound.h"
#include "core/gba/gba.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaSound.h"

GB& CurrentGB();
GBA& CurrentGBA();

struct CoreOptions coreOptions;

uint8_t systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
int systemRedShift = 0;
int systemGreenShift = 0;
int systemBlueShift = 0;
int systemColorDepth = 32;
int systemVerbose = 0;
int systemFrameSkip = 0;
int systemSpeed = 0;
int emulating = 0;
uint16_t systemGbPalette[24];

namespace headless {

// The buttons held this frame.
static uint32_t g_joy_mask = 0;
// Frames the core has finished (systemFrame()).
static int g_frames_done = 0;
// What reached the host: pictures (DrawScreen()) and sound, in bytes.
static long g_draws = 0;
static long g_sound_bytes = 0;
// Where the sound goes: called with interleaved 16-bit stereo samples
// (left first) and their count, as the core flushes them. Null drops them.
static void (*g_on_samples)(const int16_t* samples, int count) = nullptr;

// Hands the core's samples to g_on_samples, and does not wait: the
// emulation runs as fast as it can.
class CaptureSoundDriver : public SoundDriver {
  public:
    bool init(long) override { return true; }
    void pause() override {}
    void reset() override {}
    void resume() override {}
    void write(uint16_t* finalWave, int length) override {
        // length is in bytes.
        g_sound_bytes += length;
        if (g_on_samples)
            g_on_samples((const int16_t*)finalWave, length / 2);
    }
    void setThrottle(unsigned short) override {}
};

class Host : public EmulatorHost {
  public:
    uint32_t ReadJoypad(int) override { return g_joy_mask; }
    std::unique_ptr<SoundDriver> SoundInit() override {
        return std::make_unique<CaptureSoundDriver>();
    }
    void Frame() override { ++g_frames_done; }
    void DrawScreen() override { ++g_draws; }
};

static Host g_host;
static const bool g_host_registered = (SetEmulatorHost(&g_host), true);

}  // namespace headless

GB& CurrentGB() {
    static GB* gb = new GB(&headless::g_host);
    return *gb;
}

GBA& CurrentGBA() {
    static GBA* gba = new GBA(&headless::g_host);
    return *gba;
}

namespace headless {

// One frame of cycles per core, as the frontends count them.
static constexpr int kGbaTicksPerFrame = 280896;
static constexpr int kGbTicksPerFrame = 70000;

// The ROM running, and its screen.
static bool g_is_gb = false;
static int g_width = 240, g_height = 160;

struct LoadOptions {
    const char* bios = "";  // GBA BIOS file, "" for the built-in one
    bool skip_bios = true;  // skip its intro
    int save_type = GBA_SAVE_AUTO;
    const char* program = "headless";  // for messages
};

// Loads a GBA or Game Boy ROM, as the frontends do, and resets it. Sets
// g_is_gb, g_width and g_height. False, with a message, on failure.
inline bool LoadRom(const char* rom_path, const LoadOptions& o) {
    const IMAGE_TYPE rom_type = utilFindType(rom_path);
    if (rom_type == IMAGE_GB) {
        g_is_gb = true;
        g_width = (int)kGBWidth;
        g_height = (int)kGBHeight;
    } else if (rom_type != IMAGE_GBA) {
        fprintf(stderr, "%s: %s is neither a GBA nor a Game Boy image\n",
                o.program, rom_path);
        return false;
    }

    if (g_is_gb) {
        // What the SDL port does for a Game Boy ROM, minus the boot ROM and
        // the per-game overrides: load, pick the hardware from the header,
        // init the CPU, reset. gbBorderOn stays false, so the picture is the
        // plain 160x144 screen.
        gbBorderOn = false;
        // The default DMG greyscale palette, white to black in BGR555, for
        // all three palette slots; a colour game ignores it.
        systemGbPalette[0] = 0x7FFF;
        systemGbPalette[1] = 0x56B5;
        systemGbPalette[2] = 0x294A;
        systemGbPalette[3] = 0x0000;
        for (int i = 4; i < 24; ++i)
            systemGbPalette[i] = systemGbPalette[i & 3];
        if (!CurrentGB().gbLoadRom(rom_path)) {
            fprintf(stderr, "%s: gbLoadRom failed\n", o.program);
            return false;
        }
        CurrentGB().gbGetHardwareType();
        CurrentGB().gbCPUInit(nullptr, false);
        soundInit();
        CurrentGB().gbReset();
        emulating = 1;
        fprintf(stderr, "%s: Game Boy ROM, hardware type %d\n", o.program,
                CurrentGB().gbHardware);
        return true;
    }

    FILE* rf = fopen(rom_path, "rb");
    if (!rf) {
        fprintf(stderr, "%s: cannot open %s\n", o.program, rom_path);
        return false;
    }
    fseek(rf, 0, SEEK_END);
    const long rom_bytes = ftell(rf);
    fseek(rf, 0, SEEK_SET);
    std::vector<uint8_t> rom_buf((size_t)rom_bytes);
    if (fread(rom_buf.data(), 1, (size_t)rom_bytes, rf) != (size_t)rom_bytes) {
        fprintf(stderr, "%s: short read on %s\n", o.program, rom_path);
        fclose(rf);
        return false;
    }
    fclose(rf);

    coreOptions.skipBios = o.skip_bios;
    if (!CurrentGBA().CPULoadRomData((const char*)rom_buf.data(), (int)rom_bytes)) {
        fprintf(stderr, "%s: CPULoadRomData failed\n", o.program);
        return false;
    }

    // CPULoadRomData() does not resolve the save type, the frontends do, and
    // a game whose mapper is left unmapped hangs on a white screen. Follow
    // what the wxWidgets panel does after loading a ROM: for auto, scan the
    // image for the mapper's ID string, and give EEPROM a size up front so
    // an uninitialised battery cannot freeze a DMA. CPUReset() then applies
    // coreOptions.saveType, and CPUInit() decides coreOptions.useBios from
    // whether the BIOS file loaded.
    if (o.save_type == GBA_SAVE_AUTO) {
        CurrentGBA().flashDetectSaveType((int)rom_bytes);
        fprintf(stderr, "%s: detected save type %d\n", o.program,
                coreOptions.saveType);
    } else {
        coreOptions.saveType = o.save_type;
        CurrentGBA().flashSetSize(0x10000);
    }
    if (coreOptions.saveType == GBA_SAVE_EEPROM)
        CurrentGBA().eepromSetSize(SIZE_EEPROM_512);

    CurrentGBA().CPUInit(o.bios, o.bios[0] != '\0');
    if (o.bios[0] && !coreOptions.useBios)
        fprintf(stderr, "%s: BIOS %s not loaded, using HLE\n", o.program, o.bios);
    soundInit();
    CurrentGBA().CPUReset();
    emulating = 1;
    return true;
}

// The emulator running.
inline Emulator& Current() {
    return g_is_gb ? static_cast<Emulator&>(CurrentGB()) : CurrentGBA();
}

// Buttons for frame `frame`, pressed in a fixed pseudo-random pattern keyed
// to it, so two runs press the same and the game does something: a few
// frames of one key held at a time, chosen by a hash of the frame number,
// sometimes nothing. A negative seed presses nothing.
inline uint32_t PatternKeys(int frame, int seed) {
    if (seed < 0)
        return 0;
    uint32_t x = (uint32_t)(frame / 6) * 2654435761u + (uint32_t)seed * 40503u;
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    // A, B, RIGHT, LEFT, UP, DOWN; START and SELECT rarely.
    static const uint32_t keys[] = { 1, 2, 16, 32, 64, 128, 0, 0, 1, 16, 128, 64 };
    const uint32_t k = keys[x % 12];
    return (x >> 8) % 97 == 0 ? 8 : k;
}

// Runs the loaded ROM for one frame with `keys` held. The GBA core takes a
// frame's worth of ticks per call; the Game Boy core stops early at a frame
// boundary, so it is called until the core reports one through
// systemFrame(), with a cap in case the LCD is off.
inline void RunFrame(uint32_t keys) {
    g_joy_mask = keys;
    if (!g_is_gb) {
        CurrentGBA().emuMain(kGbaTicksPerFrame);
        return;
    }
    const int before = g_frames_done;
    for (int i = 0; i < 4 && g_frames_done == before; ++i)
        CurrentGB().emuMain(kGbTicksPerFrame);
}

// A 64-bit FNV-1a hash.
inline uint64_t HashBytes(const void* p, size_t n,
                          uint64_t h = 1469598103934665603ull) {
    const uint8_t* b = (const uint8_t*)p;
    for (size_t i = 0; i < n; ++i)
        h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

}  // namespace headless
