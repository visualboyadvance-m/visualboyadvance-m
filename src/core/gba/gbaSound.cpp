#include "core/gba/gbaSound.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <cstring>

#include "core/apu/Gb_Apu.h"
#include "core/apu/Multi_Buffer.h"
#include "core/base/check.h"
#include "core/base/file_util.h"
#include "core/base/null_sound_driver.h"
#include "core/base/port.h"
#include "core/base/sound_driver.h"
#include "core/gba/gba.h"
#include "core/gba/gbaGlobals.h"


#define NR10 0x60
#define NR11 0x62
#define NR12 0x63
#define NR13 0x64
#define NR14 0x65
#define NR21 0x68
#define NR22 0x69
#define NR23 0x6c
#define NR24 0x6d
#define NR30 0x70
#define NR31 0x72
#define NR32 0x73
#define NR33 0x74
#define NR34 0x75
#define NR41 0x78
#define NR42 0x79
#define NR43 0x7c
#define NR44 0x7d
#define NR50 0x80
#define NR51 0x81
#define NR52 0x84

std::unique_ptr<SoundDriver> soundDriver;

extern bool stopState; // TODO: silence sound when true


long soundSampleRate = 44100;
bool g_gbaSoundInterpolation = true;
bool soundPaused = true;
float soundFiltering = 0.5f;

static float soundVolume = 1.0f;
// Emulator channels enabled. A save state carries it too.
int soundEnableFlag = 0x3ff;


void Gba_Pcm::init()
{
    output = 0;
    last_time = 0;
    last_amp = 0;
    shift = 0;
}

void Gba_Pcm::apply_control(int idx)
{
    shift = ~gba->g_ioMem[SGCNT0_H] >> (2 + idx) & 1;

    int ch = 0;
    if ((soundEnableFlag >> idx & 0x100) && (gba->g_ioMem[NR52] & 0x80))
        ch = gba->g_ioMem[SGCNT0_H + 1] >> (idx * 4) & 3;

    Blip_Buffer* out = 0;
    switch (ch) {
    case 1:
        out = gba->stereo_buffer->right();
        break;
    case 2:
        out = gba->stereo_buffer->left();
        break;
    case 3:
        out = gba->stereo_buffer->center();
        break;
    }

    if (output != out) {
        if (output) {
            output->set_modified();
            gba->pcm_synth[0].offset(gba->soundTicks, -last_amp, output);
        }
        last_amp = 0;
        output = out;
    }
}

void Gba_Pcm::end_frame(blip_time_t time)
{
    last_time -= time;
    if (last_time < -2048)
        last_time = -2048;

    if (output)
        output->set_modified();
}

void Gba_Pcm::update(int dac)
{
    if (output) {
        blip_time_t time = gba->soundTicks;

        dac = (int8_t)dac >> shift;
        int delta = dac - last_amp;
        if (delta) {
            last_amp = dac;

            int filter = 0;
            if (g_gbaSoundInterpolation) {
                // base filtering on how long since last sample was output
                int period = time - last_time;

                int idx = (unsigned)period / 512;
                if (idx > 3)
                    idx = 3;

                static int const filters[4] = { 0, 0, 1, 2 };
                filter = filters[idx];
            }

            gba->pcm_synth[filter].offset(time, delta, output);
        }
        last_time = time;
    }
}

void Gba_Pcm_Fifo::timer_overflowed(int which_timer)
{
    if (which_timer != timer) return;

    // FIFO drain + DMA refill is gated by master sound enable
    // (NR52/SOUNDCNT_X bit 7), not by the per-channel chA/chB
    // enable bits in SOUNDCNT_H. The chA/chB bits gate the mixer
    // output below — they fold the FIFO latch into the stereo
    // output — but the DMA-refill plumbing keeps running as long
    // as master is on.
    if (!(gba->g_ioMem[NR52] & 0x80)) return;

    // Step 1: sample the request condition: the main ring has >= 4 empty
    // words. Hardware fires at most one DMA per overflow. The request only
    // makes the DMA pending; its transfer runs after DMA activation, so the
    // refill can't reach the ring before steps 2 and 3 of this overflow.
    const bool request = main_words <= 3;
    const bool empty = main_words == 0 && playing_samples == 0;

    // Step 2: refill playing buffer from ring if playing is empty.
    if (playing_samples == 0 && main_words > 0) {
        playing_samples = 4;
        main_words--;
    }

    // Step 3: consume one sample from playing buffer. Only feed the
    // mixer when the per-channel SOUNDCNT_H enable bit is set —
    // that's what those bits actually mean on hardware.
    if (playing_samples > 0) {
        count--;
        // Mask on the way in as well as on the way out: readIndex is restored
        // verbatim from a save state, so the first read after a load would
        // otherwise use it unmasked.
        dac = fifo[readIndex & 31];
        readIndex = (readIndex + 1) & 31;
        playing_samples--;
        if (enabled) {
            pcm.update(dac);
        }
    }

    // Step 4: run the requested refill.
    if (request) {
        gba->CPUCheckDMA(3, which ? 4 : 2);
        // Fallback: if no DMA is configured to service this FIFO and
        // both ring and playing were empty, write 16 bytes of silence
        // so `count` stays consistent with the visible FIFO state.
        if (empty && main_words == 0) {
            const int io_reg = which ? FIFOB_L : FIFOA_L;
            for (int n = 8; n--;) {
                gba->soundEvent16(io_reg, (uint16_t)0);
                gba->soundEvent16(io_reg + 2, (uint16_t)0);
            }
        }
    }
}

void Gba_Pcm_Fifo::write_control(int data)
{
    enabled = (data & 0x0300) ? true : false;
    timer = (data & 0x0400) ? 1 : 0;

    if (data & 0x0800) {
        // Reset
        writeIndex = 0;
        readIndex = 0;
        count = 0;
        main_words = 0;
        playing_samples = 0;
        dac = 0;
        memset(fifo, 0, sizeof fifo);
    }

    pcm.apply_control(which);
    pcm.update(dac);
}

void Gba_Pcm_Fifo::write_fifo(int data)
{
    // Hardware: writes go into the main ring buffer at the current word
    // position. Each write (regardless of size) advances the write
    // pointer by ONE WORD on hardware. VBA-M's IO routing splits 32-bit
    // writes into two halfword writes, each landing here with 2 bytes
    // of data; this naturally produces a 4-byte advance per 32-bit DMA
    // transfer (the typical case). For sub-word CPU writes that don't
    // come in matched halfword pairs, hardware would leave stale bytes
    // in the unwritten lanes - but typical audio code uses 32-bit DMA
    // exclusively, so we don't emulate that detail.
    // Both offsets are masked: writeIndex comes back from a save state
    // unmasked, and writeIndex + 1 runs one byte past the ring even for the
    // largest in-range writeIndex.
    fifo[writeIndex & 31] = data & 0xFF;
    fifo[(writeIndex + 1) & 31] = static_cast<uint8_t>(data >> 8);
    count += 2;
    writeIndex = (writeIndex + 2) & 31;

    // Hardware constraint: the ring is 7 words (28 bytes) plus the
    // separate playing buffer (4 bytes) = 32 bytes total capacity.
    // Writes pile bytes into the main ring; main_words is the count
    // of (possibly-partial) word slots occupied by the new data.
    int target_main_bytes = count - playing_samples;
    if (target_main_bytes < 0) target_main_bytes = 0;
    int new_main_words = (target_main_bytes + 3) / 4;  // ceil to whole words

    if (new_main_words > 7) {
        // Hardware: ring overflow resets the FIFO to empty.
        writeIndex = 0;
        readIndex = 0;
        count = 0;
        main_words = 0;
        playing_samples = 0;
        memset(fifo, 0, sizeof fifo);
    } else {
        main_words = new_main_words;
    }
}

void GBA::apply_control()
{
    pcm[0].pcm.apply_control(0);
    pcm[1].pcm.apply_control(1);
}

static int gba_to_gb_sound(int addr)
{
    static const int table[0x40] = {
        0xFF10,      0, 0xFF11, 0xFF12, 0xFF13, 0xFF14,      0,      0, // 0x60
        0xFF16, 0xFF17,      0,      0, 0xFF18, 0xFF19,      0,      0, // 0x68
        0xFF1A,      0, 0xFF1B, 0xFF1C, 0xFF1D, 0xFF1E,      0,      0, // 0x70
        0xFF20, 0xFF21,      0,      0, 0xFF22, 0xFF23,      0,      0, // 0x78
        0xFF24, 0xFF25,      0,      0, 0xFF26,      0,      0,      0, // 0x80
             0,      0,      0,      0,      0,      0,      0,      0, // 0x88
        0xFF30, 0xFF31, 0xFF32, 0xFF33, 0xFF34, 0xFF35, 0xFF36, 0xFF37, // 0x90
        0xFF38, 0xFF39, 0xFF3A, 0xFF3B, 0xFF3C, 0xFF3D, 0xFF3E, 0xFF3F, // 0x98
    };
    if (addr >= 0x60 && addr < 0xA0)
        return table[addr - 0x60];
    return 0;
}

void GBA::soundEvent8(uint32_t address, uint8_t data)
{
    // Only a GBA makes these calls; the check is for the compiler.
    uint8_t* const io = g_ioMem;
    if (!io)
        return;
    int gb_addr = gba_to_gb_sound(address);
    if (gb_addr) {
        // SOUNDCNT_X (NR52) bit 7 = master sound enable. On a 1→0
        // transition, real HW disables and resets all sound state:
        // the two FIFOs, the four PSG channels, and the SOUNDCNT_L
        // mix register all clear. The PSG side is owned by gb_apu
        // and gets the NR52 write below (writing 0 to the power bit
        // kills the PSG channels at the gb_apu level). We mirror
        // the FIFO reset and the SOUNDCNT_L zeroing here.
        if (address == NR52) {
            const bool old_me = (io[NR52] & 0x80) != 0;
            const bool new_me = (data & 0x80) != 0;
            if (old_me && !new_me) {
                for (int i = 0; i < 2; ++i) {
                    pcm[i].count = 0;
                    pcm[i].readIndex = 0;
                    pcm[i].writeIndex = 0;
                    pcm[i].main_words = 0;
                    pcm[i].playing_samples = 0;
                    pcm[i].dac = 0;
                    memset(pcm[i].fifo, 0, sizeof pcm[i].fifo);
                }
                // Zero SOUNDCNT_L (NR50/NR51 = DMG channel volumes
                // and channel-to-output mapping).
                io[NR50] = 0;
                io[NR51] = 0;
                gb_apu->write_register(soundTicks, 0xFF24, 0);
                gb_apu->write_register(soundTicks, 0xFF25, 0);
            }
        }

        io[address] = data;
        gb_apu->write_register(soundTicks, gb_addr, data);

        if (address == NR52) {
            apply_control();
            // Game writes to NR52 mask out bits 0-3 (they are R-only),
            // which would leave g_ioMem[NR52] showing those bits as 0
            // until the next CPU read or psoundTickfn refresh repopulates
            // them. Tools that inspect raw memory (Memory Viewer, IO
            // Viewer's direct g_ioMem fetch, save-state analysis, lua
            // mem_read) would briefly see stale zeros. Real HW
            // continuously reflects channel-on state regardless of
            // writes — refilling bits 0-3 here matches that and means
            // any subsequent debug read sees the live status.
            //
            // Calling soundReadNR52() does the (apu_status | master)
            // compose and writeback in one place — this is the same
            // helper used by the CPU read hook, by gba.cpp's pre-
            // systemDrawScreen refresh, and by psoundTickfn's end-of-
            // frame refresh. Keep them all going through this single
            // function so future edits to the compose logic land in one
            // place.
            (void)soundReadNR52();
        }
    }

    // TODO: what about byte writes to SGCNT0_H etc.?
}

void GBA::apply_volume(bool apu_only)
{
    if (!apu_only)
        soundVolume_ = soundVolume;

    if (gb_apu) {
        static float const apu_vols[4] = { 0.25f, 0.5f, 1.0f, 0.25f };
        gb_apu->volume(soundVolume_ * apu_vols[g_ioMem[SGCNT0_H] & 3]);
    }

    if (!apu_only) {
        double synth_vol = 0.66 / 256.0 * soundVolume_;
        pcm_synth[0].volume(synth_vol);
        pcm_synth[1].volume(synth_vol);
        pcm_synth[2].volume(synth_vol);
    }
}

void GBA::write_SGCNT0_H(int data)
{
    // Only a GBA makes these calls; the check is for the compiler.
    uint8_t* const io = g_ioMem;
    if (!io)
        return;
    WRITE16LE(&io[SGCNT0_H], data & 0x770F);
    pcm[0].write_control(data);
    pcm[1].write_control(data >> 4);
    apply_volume(true);
}

void GBA::soundEvent16(uint32_t address, uint16_t data)
{
    // Only a GBA makes these calls; the check is for the compiler.
    uint8_t* const io = g_ioMem;
    if (!io)
        return;
    // g_ioMem is allocated by CPUInit()/CPUReset() before any register write
    // reaches here, but it is a global initialized to null, and under LTO gcc
    // propagates that initializer into this function when it is inlined into
    // CPUUpdateRegister(). The writes below then look like stores through a
    // null pointer ("writing 2 bytes into a region of size 0"). The check is
    // cheap, states the invariant, and gives gcc the fact it is missing.
    VBAM_CHECK(io);

    switch (address) {
    case SGCNT0_H:
        write_SGCNT0_H(data);
        break;

    case FIFOA_L:
    case FIFOA_H:
        pcm[0].write_fifo(data);
        WRITE16LE(&io[address], data);
        break;

    case FIFOB_L:
    case FIFOB_H:
        pcm[1].write_fifo(data);
        WRITE16LE(&io[address], data);
        break;

    case SOUNDBIAS:
        data &= 0xC3FF;
        WRITE16LE(&io[address], data);
        break;

    default:
        soundEvent8(address & ~1, (uint8_t)(data)); // even
        soundEvent8(address | 1, (uint8_t)(data >> 8)); // odd
        break;
    }
}

void GBA::soundTimerOverflow(int timer)
{
    pcm[0].timer_overflowed(timer);
    pcm[1].timer_overflowed(timer);
}

uint8_t GBA::soundReadNR52()
{
    // Only a GBA makes these calls; the check is for the compiler.
    uint8_t* const io = g_ioMem;
    if (!io)
        return 0;
    // SOUNDCNT_X (NR52) compose-and-writeback helper. This is the
    // single source of truth for what bits 0-3 of NR52 should hold;
    // every other path that needs g_ioMem[NR52] to reflect the live
    // PSG channel-on status calls this function. Currently four call
    // sites:
    //
    //   1. Game-side CPU reads of 0x04000084. Routed through
    //      CPUReadByte/HalfWord/Memory in gbaInline.h, which call this
    //      and use the returned value.
    //   2. Game-side CPU writes to NR52 (soundEvent8). Bits 0-3 are
    //      masked off by the write path (they are R-only), which would
    //      leave g_ioMem[NR52] showing zeros there. Calling this after
    //      the write refills them so subsequent debug reads of g_ioMem
    //      see the live status.
    //   3. Right before systemDrawScreen() in gba.cpp's CPULoop, so the
    //      wx Memory Viewer / IO Viewer (which read g_ioMem directly
    //      via CPUReadMemoryQuick / direct array indexing, bypassing
    //      the read hook) see this frame's state, not last frame's.
    //   4. psoundTickfn at end-of-frame, so any tool that polls between
    //      frames sees fresh state even if no other refresh fired.
    //
    // Composition:
    //   bit 7    = master sound enable (R/W; tracked in g_ioMem[NR52])
    //   bits 4-6 = 0 (unused on real HW)
    //   bits 0-3 = R-only PSG channel-ON flags. On real HW these are
    //              continuously driven by the APU's per-channel
    //              `enabled` signal — set when a channel is triggered,
    //              cleared when its length counter expires (envelope
    //              ending does NOT clear). Gb_Apu::read_register at
    //              GB-side address 0xFF26 builds this nibble from the
    //              live `enabled` flag of square1, square2, wave, and
    //              noise.
    //
    // Side effect: this function also writes the composed value back
    // into g_ioMem[NR52]. That's how the four call sites above can
    // share state — each call brings g_ioMem in sync with APU truth.
    // Real HW's bits 0-3 are combinational rather than stored, so this
    // writeback is consistent with HW behavior, not a workaround.
    if (!gb_apu)
        return io[NR52];
    const uint8_t apu_status = gb_apu->read_register(soundTicks, 0xFF26);
    const uint8_t master = io[NR52] & 0x80;
    const uint8_t composed = (uint8_t)((apu_status & 0x0F) | master);
    io[NR52] = composed;
    return composed;
}

void GBA::end_frame(blip_time_t time)
{
    pcm[0].pcm.end_frame(time);
    pcm[1].pcm.end_frame(time);

    gb_apu->end_frame(time);
    stereo_buffer->end_frame(time);
}

#ifdef __LIBRETRO__
void flush_samples(Emulator& emu, Multi_Buffer* buffer)
{
    // Each caller's own: two emulators may flush at once.
    uint16_t soundFinalWave[2048];
    long numSamples = buffer->samples_avail();
    if (!soundDriver || !emu.emuIsMain) {
        while (numSamples > 0) {
            const long n = numSamples > 2048 ? 2048 : numSamples;
            buffer->read_samples((blip_sample_t*)soundFinalWave, n);
            numSamples -= n;
        }
        return;
    }
    if ((static_cast<size_t>(numSamples) * 2) > sizeof(soundFinalWave)) {
        // when there is more than 1-frame worth of samples, we
        // split it so as not to overflow our buffer.
        // Flush samples 2048 samples at a time
        while (numSamples > 2048) {
            buffer->read_samples((blip_sample_t*)soundFinalWave, 2048);
            soundDriver->write(soundFinalWave, 2048);
            numSamples -= 2048;
        }
        if (numSamples) {
            // flush remaining samples
            buffer->read_samples((blip_sample_t*)soundFinalWave, numSamples);
            soundDriver->write(soundFinalWave, static_cast<int>(numSamples));
        }
    } else {
        buffer->read_samples((blip_sample_t*)soundFinalWave, numSamples);
        soundDriver->write(soundFinalWave, static_cast<int>(numSamples));
        emu.host()->OnWriteDataToSoundBuffer(soundFinalWave, static_cast<int>(numSamples));
    }
}
#else
void flush_samples(Emulator& emu, Multi_Buffer* buffer)
{
    // We want to write the data frame by frame to support legacy audio drivers
    // that don't use the length parameter of the write method.
    // TODO: Update the Win32 audio drivers (DS, OAL, XA2), and flush all the
    // samples at once to help reducing the audio delay on all platforms.
    int soundBufferLen = (emu.emuSoundSampleRate() / 60) * 4;
    // Each caller's own: two emulators may flush at once.
    uint16_t soundFinalWave[2048];
    VBAM_CHECK(soundBufferLen <= (int)sizeof soundFinalWave);

    // soundBufferLen should have a whole number of sample pairs
    assert(soundBufferLen % (2 * sizeof *soundFinalWave) == 0);

    // number of samples in output buffer
    int const out_buf_size = soundBufferLen / sizeof *soundFinalWave;

    // Keep filling and writing soundFinalWave until it can't be fully filled
    while (buffer->samples_avail() >= out_buf_size) {
        buffer->read_samples((blip_sample_t*)soundFinalWave, out_buf_size);
        // A frame run again (the rollback link) was heard the first time,
        // and one run to catch up is not heard.
        if (emu.emuQuiet())
            continue;
        // An emulator not heard gives them to its host only (button press
        // mode's player 2 sends them to the other player).
        if (!emu.emuIsMain) {
            emu.host()->OnWriteDataToSoundBuffer(soundFinalWave, soundBufferLen);
            continue;
        }
        // Without a driver, they are dropped.
        if (!soundDriver)
            continue;
        if (soundPaused)
            soundResume();

        if (emu.emuTape) {
            const auto before = std::chrono::steady_clock::now();
            soundDriver->write(soundFinalWave, soundBufferLen);
            emu.emuSoundWaitMs += std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - before).count();
        } else {
            soundDriver->write(soundFinalWave, soundBufferLen);
        }
        emu.host()->OnWriteDataToSoundBuffer(soundFinalWave, soundBufferLen);
    }
}
#endif // ! __LIBRETRO__

void GBA::apply_filtering()
{
    soundFiltering_ = soundFiltering;

    int const base_freq = (int)(32768 - soundFiltering_ * 16384);
    int const nyquist = stereo_buffer->sample_rate() / 2;

    for (int i = 0; i < 3; i++) {
        int cutoff = base_freq >> i;
        if (cutoff > nyquist)
            cutoff = nyquist;
        pcm_synth[i].treble_eq(blip_eq_t(0, 0, stereo_buffer->sample_rate(), cutoff));
    }
}

void GBA::psoundTickfn()
{
    if (gb_apu && stereo_buffer) {
        // End-of-frame refresh of g_ioMem[NR52] (call site #4 of
        // soundReadNR52 — see that function for why this is done).
        // Must come before end_frame: end_frame resets gb_apu's
        // internal time origin, after which read_register(soundTicks)
        // would fire its `time >= last_time` assertion.
        (void)soundReadNR52();

        // Run sound hardware to present
        end_frame(soundTicks);

        flush_samples(*this, stereo_buffer);

        // Settings changed since the last frame. A new sample rate means
        // a new stereo buffer, which takes the rest along.
        if (soundSampleRate_ != emuSoundSampleRate()) {
            remake_stereo_buffer();
        } else {
            if (soundFiltering_ != soundFiltering)
                apply_filtering();

            if (soundVolume_ != soundVolume)
                apply_volume();

            if (soundEnableFlag_ != soundEnableFlag)
                apply_muting();
        }
    }

    soundTicks = 0;
}

void GBA::apply_muting()
{
    if (!stereo_buffer || !g_ioMem)
        return;
    soundEnableFlag_ = soundEnableFlag;

    // PCM
    apply_control();

    if (gb_apu) {
        // APU
        for (int i = 0; i < 4; i++) {
            if (soundEnableFlag >> i & 1)
                gb_apu->set_output(stereo_buffer->center(),
                    stereo_buffer->left(), stereo_buffer->right(), i);
            else
                gb_apu->set_output(0, 0, 0, i);
        }
    }
}

void GBA::reset_apu()
{
    gb_apu->reset(gb_apu->mode_agb, true);

    if (stereo_buffer)
        stereo_buffer->clear();

    soundTicks = 0;
}

void soundShutdown()
{
    soundDriver.reset();

    systemOnSoundShutdown();
}

void soundPause()
{
    soundPaused = true;
    if (soundDriver)
        soundDriver->pause();
}

void soundResume()
{
    soundPaused = false;
    if (soundDriver)
        soundDriver->resume();
}

void soundSetVolume(float volume)
{
    soundVolume = volume;
}

float soundGetVolume()
{
    return soundVolume;
}

void soundSetEnable(int channels)
{
    // The emulator applies it at the end of its frame.
    soundEnableFlag = channels;
}

int soundGetEnable()
{
    return (soundEnableFlag & 0x30f);
}

void GBA::soundReset()
{
    // The sound driver and its pause are the player's emulator's.
    if (emuIsMain && soundDriver) {
        soundDriver->pause();
        soundDriver->reset();
    }

    if (gb_apu) {
        gb_apu->end_frame(soundTicks);
        reset_apu();
    }

    remake_stereo_buffer();

    soundTicks = 0;
    if (emuIsMain)
        soundPaused = 1;

    soundEvent8(NR52, (uint8_t)0x80);
}

bool soundInit()
{
    soundDriver = systemSoundInit();
    if (!soundDriver)
        return false;

    if (!soundDriver->init(soundSampleRate)) {
        // The selected driver failed to initialize (e.g. no working audio
        // device, or one whose playback has stalled). Fall back to the null
        // driver so emulation still runs, paced to real time, rather than
        // failing outright.
        soundDriver = std::make_unique<NullSoundDriver>();
        if (!soundDriver->init(soundSampleRate)) {
            soundDriver.reset();
            return false;
        }
    }

    soundPaused = true;
    return true;
}

void soundSetThrottle(unsigned short _throttle)
{
    if (!soundDriver)
        return;
    soundDriver->setThrottle(_throttle);
}

long soundGetSampleRate()
{
    return soundSampleRate;
}

long Emulator::emuSoundSampleRate() const
{
    return emuSampleRate ? emuSampleRate : soundSampleRate;
}

void soundSetSampleRate(long sampleRate)
{
    if (soundSampleRate != sampleRate) {
        if (systemCanChangeSoundQuality()) {
            soundShutdown();
            soundSampleRate = sampleRate;
            soundInit();
        } else {
            soundSampleRate = sampleRate;
        }
        // The emulator remakes its buffers at the end of its frame.
    }
}


#define SKIP(type, name)          \
    {                             \
        dummy_state, sizeof(type) \
    }

#define LOAD(type, name)    \
    {                       \
        &name, sizeof(type) \
    }


// The save state tables of gbaSound.cpp: where each field is, in this object.
void GBA::InitStateTables_gbaSound()
{
#ifndef __LIBRETRO__
    // Old GBA sound state format
    {
        const variable_desc table[] = {
    SKIP(int, soundPaused),
    SKIP(int, soundPlay),
    SKIP(int, soundTicks),
    SKIP(int, SOUND_CLOCK_TICKS),
    SKIP(int, soundLevel1),
    SKIP(int, soundLevel2),
    SKIP(int, soundBalance),
    SKIP(int, soundMasterOn),
    SKIP(int, soundIndex),
    SKIP(int, sound1On),
    SKIP(int, sound1ATL),
    SKIP(int, sound1Skip),
    SKIP(int, sound1Index),
    SKIP(int, sound1Continue),
    SKIP(int, sound1EnvelopeVolume),
    SKIP(int, sound1EnvelopeATL),
    SKIP(int, sound1EnvelopeATLReload),
    SKIP(int, sound1EnvelopeUpDown),
    SKIP(int, sound1SweepATL),
    SKIP(int, sound1SweepATLReload),
    SKIP(int, sound1SweepSteps),
    SKIP(int, sound1SweepUpDown),
    SKIP(int, sound1SweepStep),
    SKIP(int, sound2On),
    SKIP(int, sound2ATL),
    SKIP(int, sound2Skip),
    SKIP(int, sound2Index),
    SKIP(int, sound2Continue),
    SKIP(int, sound2EnvelopeVolume),
    SKIP(int, sound2EnvelopeATL),
    SKIP(int, sound2EnvelopeATLReload),
    SKIP(int, sound2EnvelopeUpDown),
    SKIP(int, sound3On),
    SKIP(int, sound3ATL),
    SKIP(int, sound3Skip),
    SKIP(int, sound3Index),
    SKIP(int, sound3Continue),
    SKIP(int, sound3OutputLevel),
    SKIP(int, sound4On),
    SKIP(int, sound4ATL),
    SKIP(int, sound4Skip),
    SKIP(int, sound4Index),
    SKIP(int, sound4Clock),
    SKIP(int, sound4ShiftRight),
    SKIP(int, sound4ShiftSkip),
    SKIP(int, sound4ShiftIndex),
    SKIP(int, sound4NSteps),
    SKIP(int, sound4CountDown),
    SKIP(int, sound4Continue),
    SKIP(int, sound4EnvelopeVolume),
    SKIP(int, sound4EnvelopeATL),
    SKIP(int, sound4EnvelopeATLReload),
    SKIP(int, sound4EnvelopeUpDown),
    LOAD(int, soundEnableFlag),
    SKIP(int, soundControl),
    LOAD(int, pcm[0].readIndex),
    LOAD(int, pcm[0].count),
    LOAD(int, pcm[0].writeIndex),
    SKIP(uint8_t, soundDSAEnabled), // was bool, which was one byte on MS compiler
    SKIP(int, soundDSATimer),
    LOAD(uint8_t[32], pcm[0].fifo),
    LOAD(uint8_t, soundState.soundDSAValue),
    LOAD(int, pcm[1].readIndex),
    LOAD(int, pcm[1].count),
    LOAD(int, pcm[1].writeIndex),
    SKIP(int, soundDSBEnabled),
    SKIP(int, soundDSBTimer),
    LOAD(uint8_t[32], pcm[1].fifo),
    LOAD(int, soundState.soundDSBValue),

    // skipped manually
    //LOAD( int, soundBuffer[0][0], 6*735 },
    //LOAD( int, soundFinalWave[0], 2*735 },
    { NULL, 0 }
        };
        static_assert(sizeof(table) == sizeof(old_gba_state), "old_gba_state size");
        std::copy(std::begin(table), std::end(table), old_gba_state);
    }
    {
        const variable_desc table[] = {
    LOAD(uint8_t[0x20], soundState.apu.regs[0x20]),
    SKIP(int, sound3Bank),
    SKIP(int, sound3DataSize),
    SKIP(int, sound3ForcedOutput),
    { NULL, 0 }
        };
        static_assert(sizeof(table) == sizeof(old_gba_state2), "old_gba_state2 size");
        std::copy(std::begin(table), std::end(table), old_gba_state2);
    }
#endif
    // New state format
    {
        const variable_desc table[] = {
    // PCM
    LOAD(int, pcm[0].readIndex),
    LOAD(int, pcm[0].count),
    LOAD(int, pcm[0].writeIndex),
    LOAD(uint8_t[32], pcm[0].fifo),
    LOAD(int, pcm[0].dac),

    SKIP(int[4], room_for_expansion),

    LOAD(int, pcm[1].readIndex),
    LOAD(int, pcm[1].count),
    LOAD(int, pcm[1].writeIndex),
    LOAD(uint8_t[32], pcm[1].fifo),
    LOAD(int, pcm[1].dac),

    SKIP(int[4], room_for_expansion),

    // APU
    LOAD(uint8_t[0x40], soundState.apu.regs), // last values written to registers and wave RAM (both banks)
    LOAD(int, soundState.apu.frame_time), // clocks until next frame sequencer action
    LOAD(int, soundState.apu.frame_phase), // next step frame sequencer will run

    LOAD(int, soundState.apu.sweep_freq), // sweep's internal frequency register
    LOAD(int, soundState.apu.sweep_delay), // clocks until next sweep action
    LOAD(int, soundState.apu.sweep_enabled),
    LOAD(int, soundState.apu.sweep_neg), // obscure internal flag
    LOAD(int, soundState.apu.noise_divider),
    LOAD(int, soundState.apu.wave_buf), // last read byte of wave RAM

    LOAD(int[4], soundState.apu.delay), // clocks until next channel action
    LOAD(int[4], soundState.apu.length_ctr),
    LOAD(int[4], soundState.apu.phase), // square/wave phase, noise LFSR
    LOAD(int[4], soundState.apu.enabled), // internal enabled flag

    LOAD(int[3], soundState.apu.env_delay), // clocks until next envelope action
    LOAD(int[3], soundState.apu.env_volume),
    LOAD(int[3], soundState.apu.env_enabled),

    // Took the first expansion slot, which older states wrote as zero, so
    // they load with the mixer grid restarting at the load point.
    LOAD(int, soundState.apu.noise_mix_delay), // clocks to the next AGB mixer sample

    SKIP(int[12], room_for_expansion),

    // Emulator
    LOAD(int, soundEnableFlag),
    LOAD(int, soundTicks),
    SKIP(int[14], room_for_expansion),

    { NULL, 0 }
        };
        static_assert(sizeof(table) == sizeof(gba_state), "gba_state size");
        std::copy(std::begin(table), std::end(table), gba_state);
    }
}

void GBA::remake_stereo_buffer()
{
    uint8_t* const io = g_ioMem;
    if (!io)
        return;

    for (int i = 0; i < 2; i++) {
        pcm[i].gba = this;
        pcm[i].pcm.gba = this;
    }
    soundSampleRate_ = emuSoundSampleRate();

    // Clears pointers kept to old stereo_buffer
    pcm[0].pcm.init();
    pcm[1].pcm.init();

    // APU
    if (!gb_apu) {
        gb_apu = new Gb_Apu; // TODO: handle out of memory
        reset_apu();
    }

    gb_apu->save_state(&soundState.apu);

    // Stereo_Buffer
    delete stereo_buffer;
    stereo_buffer = 0;

    stereo_buffer = new Stereo_Buffer; // TODO: handle out of memory
    stereo_buffer->set_sample_rate(soundSampleRate_); // TODO: handle out of memory
    stereo_buffer->clock_rate(gb_apu->clock_rate);

    // Reapply APU register values from g_ioMem
    for (int addr = NR10; addr <= NR52; ++addr) {
        const int gb_reg = gba_to_gb_sound(addr);

        if (addr == NR52)
            io[addr] |= 0x80;

        if (gb_reg >= 0xFF10) {
            soundState.apu.regs[gb_reg - 0xFF10] = io[addr];
        }
    }

    // Reapply wave RAM
    memcpy(&soundState.apu.regs[0x20], &io[0x90], 0x10);
    memcpy(&soundState.apu.regs[0x30], &io[0x90], 0x10);

    // PCM
    pcm[0].which = 0;
    pcm[1].which = 1;
    apply_filtering();

    // Volume Level
    gb_apu->load_state(soundState.apu);
    write_SGCNT0_H(READ16LE(&io[SGCNT0_H]) & 0x770F);

    apply_muting();
    apply_volume();
}

size_t GBA::soundTimingStateSize()
{
    return 5 * sizeof(int);
}

void GBA::soundTimingStateSave(uint8_t* out)
{
    const int v[5] = { pcm[0].main_words, pcm[0].playing_samples, pcm[1].main_words,
        pcm[1].playing_samples, soundTicks };
    memcpy(out, v, sizeof(v));
}

void GBA::soundTimingStateLoad(const uint8_t* in)
{
    int v[5];
    memcpy(v, in, sizeof(v));
    pcm[0].main_words = v[0];
    pcm[0].playing_samples = v[1];
    pcm[1].main_words = v[2];
    pcm[1].playing_samples = v[3];
    soundTicks = v[4];
}

#ifndef __LIBRETRO__
void GBA::soundSaveGame(gzFile out)
{
    gb_apu->save_state(&soundState.apu);

    // Be sure areas for expansion get written as zero
    memset(dummy_state, 0, sizeof dummy_state);

    utilWriteData(out, gba_state);
}

// Reads and discards count bytes from in
static void skip_read(gzFile in, int count)
{
    char buf[512];

    while (count) {
        int n = sizeof buf;
        if (n > count)
            n = count;

        count -= n;
        utilGzRead(in, buf, n);
    }
}

void GBA::soundReadGameOld(gzFile in, int version)
{
    // Only a GBA makes these calls; the check is for the compiler.
    uint8_t* const io = g_ioMem;
    if (!io)
        return;
    // Read main data
    utilReadData(in, old_gba_state);
    skip_read(in, 6 * 735 + 2 * 735);

    // Copy APU regs
    static constexpr std::array<int, 21> regs_to_copy {
        NR10, NR11, NR12, NR13, NR14,
        NR21, NR22, NR23, NR24,
        NR30, NR31, NR32, NR33, NR34,
        NR41, NR42, NR43, NR44,
        NR50, NR51, NR52,
    };

    io[NR52] |= 0x80; // old sound played even when this wasn't set (power on)

    for (const int gba_reg: regs_to_copy) {
        const int gb_reg = gba_to_gb_sound(gba_reg);
        if (gb_reg >= 0xFF10) {
            soundState.apu.regs[gb_reg - 0xFF10] = io[gba_reg];
        }
    }

    // Copy wave RAM to both banks
    memcpy(&soundState.apu.regs[0x20], &io[0x90], 0x10);
    memcpy(&soundState.apu.regs[0x30], &io[0x90], 0x10);

    // Read both banks of wave RAM if available
    if (version >= SAVE_GAME_VERSION_3)
        utilReadData(in, old_gba_state2);

    // Restore PCM
    pcm[0].dac = soundState.soundDSAValue;
    pcm[1].dac = soundState.soundDSBValue;

    (void)utilReadInt(in); // ignore quality
}

#include <stdio.h>

void GBA::soundReadGame(gzFile in, int version)
{
    // Prepare APU and default state
    reset_apu();
    pcm[0].pcm.init();
    pcm[1].pcm.init();
    gb_apu->save_state(&soundState.apu);

    if (version > SAVE_GAME_VERSION_9)
        utilReadData(in, gba_state);
    else
        soundReadGameOld(in, version);

    gb_apu->load_state(soundState.apu);
    write_SGCNT0_H(READ16LE(&g_ioMem[SGCNT0_H]) & 0x770F);


    // Recompute main_words / playing_samples from loaded `count` (these
    // aren't saved in the state). Conservative split: assume playing
    // buffer is full first, rest in main ring.
    for (int i = 0; i < 2; ++i) {
        // readIndex and writeIndex are restored as raw ints and index the
        // 32-byte ring. Emulation re-masks them after every increment, so
        // this applies the same bound to values that skipped that path.
        pcm[i].readIndex &= 31;
        pcm[i].writeIndex &= 31;

        int c = pcm[i].count;
        if (c < 0) c = 0;
        if (c > 32) c = 32;
        if (c >= 4) {
            pcm[i].playing_samples = 4;
            int rem = c - 4;
            pcm[i].main_words = (rem + 3) / 4;
            if (pcm[i].main_words > 7) pcm[i].main_words = 7;
        } else {
            pcm[i].playing_samples = c;
            pcm[i].main_words = 0;
        }
    }

    apply_muting();
}
#endif // !__LIBRETRO__

#ifdef __LIBRETRO__
void GBA::soundSaveGame(uint8_t*& out)
{
    gb_apu->save_state(&soundState.apu);

    // Be sure areas for expansion get written as zero
    memset(dummy_state, 0, sizeof dummy_state);

    utilWriteDataMem(out, gba_state);
}

void GBA::soundReadGame(const uint8_t*& in)
{
    // Prepare APU and default state
    reset_apu();
    pcm[0].pcm.init();
    pcm[1].pcm.init();
    gb_apu->save_state(&soundState.apu);

    utilReadDataMem(in, gba_state);

    gb_apu->load_state(soundState.apu);
    write_SGCNT0_H(READ16LE(&g_ioMem[SGCNT0_H]) & 0x770F);


    // Recompute main_words / playing_samples from loaded `count` (these
    // aren't saved in the state). Conservative split: assume playing
    // buffer is full first, rest in main ring.
    for (int i = 0; i < 2; ++i) {
        // readIndex and writeIndex are restored as raw ints and index the
        // 32-byte ring. Emulation re-masks them after every increment, so
        // this applies the same bound to values that skipped that path.
        pcm[i].readIndex &= 31;
        pcm[i].writeIndex &= 31;

        int c = pcm[i].count;
        if (c < 0) c = 0;
        if (c > 32) c = 32;
        if (c >= 4) {
            pcm[i].playing_samples = 4;
            int rem = c - 4;
            pcm[i].main_words = (rem + 3) / 4;
            if (pcm[i].main_words > 7) pcm[i].main_words = 7;
        } else {
            pcm[i].playing_samples = c;
            pcm[i].main_words = 0;
        }
    }

    apply_muting();
}
#endif // __LIBRETRO__
