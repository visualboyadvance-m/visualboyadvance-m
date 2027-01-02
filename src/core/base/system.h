#ifndef VBAM_CORE_BASE_SYSTEM_H_
#define VBAM_CORE_BASE_SYSTEM_H_

#ifdef __DJGPP__
#define __SYS_WTIME_H
#endif

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <vector>

#include "core/base/script_hooks.h"
#include "core/base/sound_driver.h"

#define SYSTEM_SAVE_UPDATED 30
#define SYSTEM_SAVE_NOT_UPDATED 0

enum IMAGE_TYPE {
    IMAGE_UNKNOWN = -1,
    IMAGE_GBA = 0, 
    IMAGE_GB = 1
};

class EmulatorHost;
class FrameTape;

// One emulated console. The Game Boy and the Game Boy Advance cores are
// subclasses (GB in core/gb/gb.h, GBA in core/gba/gba.h); everything a
// console needs is in its object, so several can run at once, each in a
// thread of its own if wanted. A frontend creates one for the game it
// loads and calls it through this interface.
class Emulator {
public:
    // The host is the frontend's: the emulator draws, plays sound and reads
    // the buttons through it. Null means the one set with SetEmulatorHost().
    explicit Emulator(EmulatorHost* host);
    virtual ~Emulator();
    Emulator(const Emulator&) = delete;
    Emulator& operator=(const Emulator&) = delete;

    // An emulator starts zeroed, as its state did when it was globals:
    // members without an initializer read as 0 until the game sets them.
    // The member initializers run after this. Make emulators with new.
    static void* operator new(std::size_t size)
    {
        void* p = ::operator new(size);
        std::memset(p, 0, size);
        return p;
    }
    static void operator delete(void* p) { ::operator delete(p); }

    EmulatorHost* host() const { return host_; }

    // Runs the emulation for about `ticks` clock ticks; it returns early at
    // the end of a frame.
    virtual void emuMain(int ticks) = 0;
    virtual void emuReset() = 0;
    // Frees the game; the object can load another.
    virtual void emuCleanUp() = 0;
    virtual bool emuReadBattery(const char*) { return false; }
    virtual bool emuWriteBattery(const char*) { return false; }
#ifdef __LIBRETRO__
    virtual bool emuReadState(const uint8_t*) = 0;
    virtual unsigned emuWriteState(uint8_t*) = 0;
#else
    virtual bool emuReadState(const char*) = 0;
    virtual bool emuWriteState(const char*) = 0;
#endif
    // Save states in memory (rewind).
    virtual bool emuReadMemState(char*, int) { return false; }
    virtual bool emuWriteMemState(char*, int, long&) { return false; }
#ifndef __LIBRETRO__
    // A snapshot: the save state, uncompressed, replacing `out`'s contents,
    // and one put back. For the rollback link, which takes one every frame
    // (doc/link-rollback.md).
    virtual bool emuSnapshot(std::vector<uint8_t>&) { return false; }
    virtual bool emuRestore(const std::vector<uint8_t>&) { return false; }
#endif
    virtual bool emuWritePNG(const char*) { return false; }
    virtual bool emuWriteBMP(const char*) { return false; }
    // The ARM CPSR from its flags (Game Boy Advance only).
    virtual void emuUpdateCPSR() {}

    // Whether the debugger works with this console.
    bool emuHasDebugger = false;
    // Clock ticks to emulate per emuMain() call.
    int emuCount = 0;
    // The picture: the core allocates it when it loads a game, draws each
    // frame into it and frees it in emuCleanUp(); the frontend shows it when
    // the host's DrawScreen() is called. The layout is the core's (a spare
    // row above and a spare pixel after each row; see the frontends).
    uint8_t* g_pix = nullptr;
    // The BIOS (GBA) or boot ROM (Game Boy), allocated by the core.
    uint8_t* g_bios = nullptr;
    // Whether this is the emulator the player plays, which drives what the
    // frontend shares: its sound goes to the process's sound driver
    // (soundInit()) and its speed-up button sets coreOptions.speedup. Off
    // for one that runs beside it, such as one in a thread of its own,
    // whose samples are dropped.
    bool emuIsMain = true;
    // The picture raw: 16 bits a pixel in the layout of the frontend's
    // 16-bit picture, with the game's own colours (BGR555) whatever the
    // frontend's depth and colour maps, and no frame skipped. For an
    // emulator whose picture goes elsewhere (button press mode's player 2,
    // whose frames go to the other player over the network).
    bool emuRawPicture = false;
    // The sample rate of its sound; 0 is the process's (soundGetSampleRate()).
    long emuSampleRate = 0;
    // What the core draws and plays with, from the above.
    int emuColorDepth() const;
    const uint16_t* emuColorMap16() const;
    int emuFrameSkip() const;
    long emuSoundSampleRate() const;
    // Frames until the frontend writes the battery save: the core sets it
    // to SYSTEM_SAVE_UPDATED when the game writes its battery memory.
    int systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
    // The rollback link's record of what each frame reads from the host
    // (core/base/rollback.h): set, the reads are recorded, or given back to
    // a frame run again, which then shows, plays and signals nothing.
    FrameTape* emuTape = nullptr;
    bool emuReplaying() const;
    // The frontend has put this console into another state between two
    // frames (FrameTape::MarkChanged()).
    void emuChanged();
    // A frame the rollback link runs to catch up with the other player:
    // it reads the host as any frame does, but shows, plays and tells the
    // host nothing, so it takes no time of the host's (its pacing, by the
    // clock or by the sound, would only make it up).
    bool emuSilent = false;
    // With a tape: how long the sound driver has kept it, in milliseconds.
    // The drivers make a frontend's pace, waiting there for room.
    double emuSoundWaitMs = 0;
    // A snapshot is being restored (emuRestore()): all of it, the battery
    // too, whatever the frontend's option to keep the battery over a state
    // load says. A frame run again must find the save chip as the frame
    // found it: its bank, its command in progress and what it holds.
    bool emuRestoringSnapshot = false;
    // A frame run again or to catch up: the host sees and hears nothing.
    bool emuQuiet() const { return emuSilent || emuReplaying(); }
    // Frames the core has finished (each systemFrame()), counting the ones
    // run again, which the host does not hear of.
    int64_t emuFrames = 0;
    // A frontend's script hooks on its memory accesses (script_hooks.h): the
    // core calls them, when their flag is on, on this emulator's reads,
    // writes and instruction fetches.
    VbamScriptMemReadFn g_vbam_script_mem_read = nullptr;
    VbamScriptMemWriteFn g_vbam_script_mem_write = nullptr;
    VbamScriptMemExecFn g_vbam_script_mem_exec = nullptr;
    int g_vbam_script_has_read_hooks = 0;
    int g_vbam_script_has_write_hooks = 0;
    int g_vbam_script_has_exec_hooks = 0;

protected:
    // What the core calls; they forward to the host. They have the names of
    // the free functions they replace, so the core's code calls them as it
    // always has.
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
    // The wall clock, as time() (a cartridge's real-time clock reads it).
    time_t systemTime();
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
    void dbgOutput(const char* s, uint32_t addr);
    void dbgSignal(int sig, int number);

    EmulatorHost* host_;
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
    // The game is linked with another player's, which the frontend says
    // (LinkHasOtherPlayer()): the games run at their own speed then,
    // whatever `throttle` is, and the speed-up button does nothing. One
    // player's emulator running faster or slower than the others' only makes
    // them wait for each other.
    bool linked = false;
    bool speedup_throttle_frame_skip = false;
    bool speedup_mute = true;
    int32_t cheatsEnabled = 1;
    int cpuDisableSfx = 0;
    int32_t cpuSaveType = 0;
    int layerSettings = 0xff00;
    int32_t rtcEnabled = 0;
    int saveType = 0;
    int32_t skipSaveGameBattery = 1;
    int32_t skipSaveGameCheats = 0;
    int useBios = 0;
    int32_t gbPrinterEnabled = 0;
    uint32_t speedup_throttle = 100;
    uint32_t speedup_frame_skip = 9;
    uint32_t throttle = 100;
    // The throttle in effect; what paces the emulator reads this one.
    uint32_t EffectiveThrottle() const { return linked ? 100 : throttle; }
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
    // For the debugger: text the game prints for it (AGBPrint, the
    // debug-output SWIs), and the game stopping on a breakpoint
    // instruction (signal 5 with the BKPT/SWI comment).
    virtual void DebugOutput(const char* /*text*/, uint32_t /*addr*/) {}
    virtual void DebugSignal(int /*sig*/, int /*number*/) {}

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

// Gives the calling thread a host of its own while it lasts: the free
// functions below, which code that is not an emulator's calls (the link,
// for one), go to it rather than to the process's. For a thread running an
// emulator the frontend does not show (button press mode's player 2).
class EmulatorHostScope {
public:
    explicit EmulatorHostScope(EmulatorHost* host);
    ~EmulatorHostScope();
    EmulatorHostScope(const EmulatorHostScope&) = delete;
    EmulatorHostScope& operator=(const EmulatorHostScope&) = delete;

private:
    EmulatorHost* previous_;
};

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
extern int systemSpeed;

// The 16-bit colour map that leaves each colour as it is.
const uint16_t* systemIdentityColorMap16();

inline int Emulator::emuColorDepth() const
{
    return emuRawPicture ? 16 : systemColorDepth;
}

inline const uint16_t* Emulator::emuColorMap16() const
{
    return emuRawPicture ? systemIdentityColorMap16() : systemColorMap16;
}

inline int Emulator::emuFrameSkip() const
{
    return emuRawPicture ? 0 : systemFrameSkip;
}

#define MAX_CHEATS 16384

#endif  // VBAM_CORE_BASE_SYSTEM_H_
