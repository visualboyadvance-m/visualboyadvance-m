#ifndef VBAM_CORE_BASE_SYSTEM_H_
#define VBAM_CORE_BASE_SYSTEM_H_

#include <cstdint>
#include <memory>

#include "core/base/sound_driver.h"

enum IMAGE_TYPE {
    IMAGE_UNKNOWN = -1,
    IMAGE_GBA = 0, 
    IMAGE_GB = 1
};

struct EmulatedSystem {
    // main emulation function
    void (*emuMain)(int);
    // reset emulator
    void (*emuReset)();
    // clean up memory
    void (*emuCleanUp)();
    // load battery file
    bool (*emuReadBattery)(const char*);
    // write battery file
    bool (*emuWriteBattery)(const char*);
#ifdef __LIBRETRO__
    // load state
    bool (*emuReadState)(const uint8_t*);
    // load state
    unsigned (*emuWriteState)(uint8_t*);
#else
    // load state
    bool (*emuReadState)(const char*);
    // save state
    bool (*emuWriteState)(const char*);
#endif
    // load memory state (rewind)
    bool (*emuReadMemState)(char*, int);
    // write memory state (rewind)
    bool (*emuWriteMemState)(char*, int, long&);
    // write PNG file
    bool (*emuWritePNG)(const char*);
    // write BMP file
    bool (*emuWriteBMP)(const char*);
    // emulator update CPSR (ARM only)
    void (*emuUpdateCPSR)();
    // emulator has debugger
    bool emuHasDebugger;
    // clock ticks to emulate
    int emuCount;
};

// Upper bound on the emulator throttle, expressed as a percentage of normal
// speed. Values above this are rejected by the UI and SDL front-end. 0 is a
// special value meaning "unlimited".
constexpr uint32_t kMaxThrottlePercent = 1000;

// The `coreOptions` object must be instantiated by the embedder.
extern struct CoreOptions {
    bool cpuIsMultiBoot = false;
    bool mirroringEnable = true;
    bool skipBios = false;
    bool parseDebug = true;
    bool speedHack = false;
    bool speedup = false;
    bool speedup_throttle_frame_skip = false;
    bool speedup_mute = true;
    int32_t cheatsEnabled = 1;
    int cpuDisableSfx = 0;
    int32_t cpuSaveType = 0;
    int layerSettings = 0xff00;
    int layerEnable = 0xff00;
    int32_t rtcEnabled = 0;
    int saveType = 0;
    int32_t skipSaveGameBattery = 1;
    int32_t skipSaveGameCheats = 0;
    int useBios = 0;
    int32_t gbPrinterEnabled = 0;
    uint32_t speedup_throttle = 100;
    uint32_t speedup_frame_skip = 9;
    uint32_t throttle = 100;
    const char* loadDotCodeFile = NULL;
    const char* saveDotCodeFile = NULL;
} coreOptions;

// What the emulator needs from the program running it: the screen, input,
// sound, sensors and messages. A frontend subclasses this and overrides what
// it supports; everything has a harmless default, so a test needs only the
// few it cares about.
class EmulatorHost {
public:
    virtual ~EmulatorHost() = default;

    // A debug log line, already formatted.
    virtual void Log(const char* /*text*/) {}
    // An error or warning for the user (one of the MSG_ ids in message.h),
    // already formatted.
    virtual void Message(int /*id*/, const char* /*text*/) {}
    // A short message shown on screen.
    virtual void ScreenMessage(const char* /*text*/) {}
    virtual void SetTitle(const char* /*title*/) {}

    // Called once per frame; true pauses emulation after it.
    virtual bool PauseOnFrame() { return false; }
    // The frame in the pixel buffer is finished: show it.
    virtual void DrawScreen() {}
    // A frame that is not shown (frame skip) is finished, for recordings.
    virtual void SendScreen() {}
    virtual void ScreenCapture(int /*number*/) {}
    virtual void ShowSpeed(int /*percent*/) {}
    // Called every frame.
    virtual void Frame() {}
    // Called every 10 frames; also writes the battery save when it changed.
    virtual void TenFrames() {}
    virtual void GbBorderOn() {}
    virtual void GbPrint(uint8_t* /*data*/, int /*len*/, int /*pages*/, int /*feed*/,
                         int /*palette*/, int /*contrast*/) {}

    // Updates the buttons; false means the frame should not be run.
    virtual bool ReadJoypads() { return true; }
    // The buttons of the given joypad, -1 for the default one.
    virtual uint32_t ReadJoypad(int /*which*/) { return 0; }
    // Milliseconds, for speed measurement.
    virtual uint32_t GetClock() { return 0; }

    // Sound output. The default plays nothing and does not wait.
    virtual std::unique_ptr<SoundDriver> SoundInit();
    virtual void OnWriteDataToSoundBuffer(const uint16_t* /*finalWave*/, int /*length*/) {}
    virtual void OnSoundShutdown() {}
    virtual bool CanChangeSoundQuality() { return false; }

    // Cartridge sensors and rumble.
    virtual void UpdateMotionSensor() {}
    virtual int GetSensorX() { return 0; }
    virtual int GetSensorY() { return 0; }
    virtual int GetSensorZ() { return 0; }
    virtual uint8_t GetSensorDarkness() { return 0; }
    virtual void CartridgeRumble(bool /*on*/) {}
    virtual void PossibleCartridgeRumble(bool /*on*/) {}
    virtual void UpdateRumbleFrame() {}
};

// The host the emulator talks to. Set it before using the emulator; until
// then a host with the defaults above is used.
void SetEmulatorHost(EmulatorHost* host);
EmulatorHost* GetEmulatorHost();

// What the core calls; they forward to the host.
void log(const char*, ...);
void systemMessage(int, const char*, ...);
bool systemPauseOnFrame();
void systemGbPrint(uint8_t*, int, int, int, int, int);
void systemScreenCapture(int);
void systemDrawScreen();
void systemSendScreen();
bool systemReadJoypads();
uint32_t systemReadJoypad(int);
uint32_t systemGetClock();
void systemSetTitle(const char*);
std::unique_ptr<SoundDriver> systemSoundInit();
void systemOnWriteDataToSoundBuffer(const uint16_t* finalWave, int length);
void systemOnSoundShutdown();
void systemScreenMessage(const char*);
void systemUpdateMotionSensor();
int systemGetSensorX();
int systemGetSensorY();
int systemGetSensorZ();
uint8_t systemGetSensorDarkness();
void systemCartridgeRumble(bool);
void systemPossibleCartridgeRumble(bool);
void updateRumbleFrame();
bool systemCanChangeSoundQuality();
void systemShowSpeed(int);
void system10Frames();
void systemFrame();
void systemGbBorderOn();
extern void (*dbgOutput)(const char* s, uint32_t addr);
extern void (*dbgSignal)(int sig, int number);
extern uint8_t  systemColorMap8[0x10000];
extern uint16_t systemColorMap16[0x10000];
extern uint32_t systemColorMap32[0x10000];
extern uint16_t systemGbPalette[24];
extern int systemRedShift;
extern int systemGreenShift;
extern int systemBlueShift;
extern int systemColorDepth;
extern int systemVerbose;
extern int systemFrameSkip;
extern int systemSaveUpdateCounter;
extern int systemSpeed;

#define MAX_CHEATS 16384
#define SYSTEM_SAVE_UPDATED 30
#define SYSTEM_SAVE_NOT_UPDATED 0

#endif  // VBAM_CORE_BASE_SYSTEM_H_
