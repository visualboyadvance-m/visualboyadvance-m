#ifndef VBAM_CORE_GBA_GBASOUND_H_
#define VBAM_CORE_GBA_GBASOUND_H_

#ifdef __DJGPP__
#define __SYS_WTIME_H
#endif

#include <cstddef>
#include <cstdint>

#include "core/apu/Blip_Buffer.h"
#include "core/apu/Gb_Apu.h"

#if !defined(__LIBRETRO__)
#include <zlib.h>
#endif  // !defined(__LIBRETRO__)

// Sound emulation setup/options and GBA sound emulation

//// Setup/options (these affect GBA and GB sound)

// Initializes sound and returns true if successful. Sets sound quality to
// current value in soundQuality global.
bool soundInit();

// sets the Sound throttle
void soundSetThrottle(unsigned short throttle);

// Manages sound volume, where 1.0 is normal
void soundSetVolume(float);
float soundGetVolume();

// Manages muting bitmask. The bits control the following channels:
// 0x001 Pulse 1
// 0x002 Pulse 2
// 0x004 Wave
// 0x008 Noise
// 0x100 PCM 1
// 0x200 PCM 2
void soundSetEnable(int mask);
int soundGetEnable();

// Pauses/resumes system sound output
void soundPause();
void soundResume();
extern bool soundPaused; // current paused state

// Cleans up sound. Afterwards, soundInit() can be called again.
void soundShutdown();

//// GBA sound options

long soundGetSampleRate();
void soundSetSampleRate(long sampleRate);

// Sound settings
extern bool g_gbaSoundInterpolation; // 1 if PCM should have low-pass filtering
extern float soundFiltering; // 0.0 = none, 1.0 = max

//// GBA sound emulation

// GBA sound registers
#define SGCNT0_H  0x82
#define SOUNDBIAS 0x88
#define FIFOA_L   0xa0
#define FIFOA_H   0xa2
#define FIFOB_L   0xa4
#define FIFOB_H   0xa6

// The emulated sound hardware is part of the GBA object (gba.h): its
// soundEvent8(), soundReset(), psoundTickfn() and the rest. Settings
// changed through the functions above reach it at the end of its next
// frame.

class GBA;
class Stereo_Buffer;

// One of the two Direct Sound PCM channels' outputs.
class Gba_Pcm {
public:
    GBA* gba = nullptr;

    void init();
    void apply_control(int idx);
    void update(int dac);
    void end_frame(blip_time_t);

private:
    Blip_Buffer* output;
    blip_time_t last_time;
    int last_amp;
    int shift;
};

// One of the two Direct Sound FIFOs.
class Gba_Pcm_Fifo {
public:
    GBA* gba = nullptr;
    int which;
    Gba_Pcm pcm;

    void write_control(int data);
    void write_fifo(int data);
    void timer_overflowed(int which_timer);

    // public only so save state routines can access it
    int readIndex;
    int count;
    int writeIndex;
    uint8_t fifo[32];
    int dac;

    // FIFO model:
    //   - 7-word ring buffer (the main FIFO storage).
    //   - 1-word (4-byte / 4-sample) playing buffer fed one word at
    //     a time from the ring.
    //   - At each timer overflow:
    //       (1) Sample whether main_words <= 3 (a DMA refill request).
    //           One DMA per overflow.
    //       (2) If the playing buffer is empty and the ring has data,
    //           move one word from ring to playing.
    //       (3) Output one sample from the playing buffer.
    //       (4) Run the requested refill. It lands after (2) and (3).
    //   - If both ring and playing are empty, the last sample is held.
    //   - CPU writes advance the write pointer by one word regardless
    //     of write size (8/16/32-bit). Sub-word writes leave stale ring
    //     data in the unwritten byte lanes.
    //   - Ring overflow resets the ring to empty.
    //
    // main_words (0..7) tracks ring word count; playing_samples (0..4)
    // tracks the playing buffer. The byte-level `count` is preserved
    // for save-state compatibility. Invariant:
    //   count == main_words*4 + playing_samples.
    int main_words;
    int playing_samples;

private:
    int timer;
    bool enabled;
};

// The APU state a save state goes through, and two fields of the old
// format.
struct GbaSoundState {
    gb_apu_state_t apu;

    // old state
    uint8_t soundDSAValue;
    int soundDSBValue;
};

class Emulator;
class Multi_Buffer;

// Writes the samples in buffer to the sound driver.
void flush_samples(Emulator& emu, Multi_Buffer* buffer);

#endif  // VBAM_CORE_GBA_GBASOUND_H_
