#include "gbSound.h"

#include <algorithm>
#include <iterator>
#include <cstring>

#include "core/apu/Effects_Buffer.h"
#include "core/apu/Gb_Apu.h"
#include "core/base/system.h"
#include "core/base/file_util.h"
#include "core/gb/gb.h"
#include "core/gb/gbGlobals.h"
#include "core/gba/gbaSound.h"


extern long soundSampleRate;







void GB::gbSoundFrameSeqAlign(int st, int to_next_st, int phase)
{
    if (gb_apu)
        gb_apu->align_frame_sequencer((blip_time_t)(st * ticks_to_time),
                                      (blip_time_t)(to_next_st * ticks_to_time),
                                      phase);
}

void GB::gbSoundDivReset(int st, bool tap_high)
{
    if (gb_apu)
        gb_apu->divider_reset((blip_time_t)(st * ticks_to_time), tap_high);
}

uint8_t GB::gbSoundRead(int st, uint16_t address)
{
    if (gb_apu && address >= NR10 && address <= 0xFF3F)
        return gb_apu->read_register((blip_time_t)(st * ticks_to_time), address);

    return gbMemory[address];
}

void GB::gbSoundEvent(int st, uint16_t address, uint8_t data)
{
    gbMemory[address] = data;

    if (gb_apu && address >= NR10 && address <= 0xFF3F)
        gb_apu->write_register((blip_time_t)(st * ticks_to_time), address, data);
}

void GB::end_frame(blip_time_t time)
{
    gb_apu->end_frame(time);
    stereo_buffer->end_frame(time);
}

void GB::apply_effects()
{
    prevSoundEnable = soundGetEnable();
    gb_effects_config_current = gb_effects_config;

    stereo_buffer->config().enabled = gb_effects_config_current.enabled;
    stereo_buffer->config().echo = gb_effects_config_current.echo;
    stereo_buffer->config().stereo = gb_effects_config_current.stereo;
    stereo_buffer->config().surround = gb_effects_config_current.surround;
    stereo_buffer->apply_config();

    for (int i = 0; i < chan_count; i++) {
        Multi_Buffer::channel_t ch = { 0, 0, 0 };
        if (prevSoundEnable >> i & 1)
            ch = stereo_buffer->channel(i);
        gb_apu->set_output(ch.center, ch.left, ch.right, i);
    }
}

void GB::gbSoundConfigEffects(gb_effects_config_t const& c)
{
    gb_effects_config = c;
}

void GB::apply_volume()
{
    soundVolume_ = soundGetVolume();

    if (gb_apu)
        gb_apu->volume(soundVolume_);
}

void GB::gbSoundTick(int st)
{
    if (gb_apu && stereo_buffer) {
        // Run sound hardware to present
        end_frame((blip_time_t)(st * ticks_to_time));

        flush_samples(*this, stereo_buffer);

        // An emulator of its own sample rate (Emulator::emuSampleRate) has
        // its buffers remade when it is set; the process's changes through
        // gbSoundSetSampleRate().
        if (emuSampleRate && stereo_buffer->sample_rate() != emuSampleRate) {
            gb_remake_stereo_buffer();
            return;
        }

        // Update effects config if it was changed
        if (memcmp(&gb_effects_config_current, &gb_effects_config,
                sizeof gb_effects_config)
            || soundGetEnable() != prevSoundEnable)
            apply_effects();

        if (soundVolume_ != soundGetVolume())
            apply_volume();
    }
}

void GB::reset_apu()
{
    Gb_Apu::mode_t mode = Gb_Apu::mode_dmg;
    if (gbHardware & 2)
        mode = Gb_Apu::mode_cgb;
    if (gbHardware & 8 || declicking)
        mode = Gb_Apu::mode_agb;
    gb_apu->reset(mode);
    gb_apu->agb_mixer((gbHardware & 8) != 0);
    gb_apu->reduce_clicks(declicking);

    if (stereo_buffer)
        stereo_buffer->clear();

    soundTicks = 0;
}

void GB::gb_remake_stereo_buffer()
{
    // APU
    if (!gb_apu) {
        gb_apu = new Gb_Apu; // TODO: handle errors
        reset_apu();
    }

    // Stereo_Buffer
    delete stereo_buffer;
    stereo_buffer = 0;

    stereo_buffer = new Simple_Effects_Buffer; // TODO: handle out of memory
    if (stereo_buffer->set_sample_rate(emuSoundSampleRate())) {
    } // TODO: handle out of memory
    stereo_buffer->clock_rate(gb_apu->clock_rate);

    // Multi_Buffer
    static int const chan_types[chan_count] = {
        Multi_Buffer::wave_type + 1, Multi_Buffer::wave_type + 2,
        Multi_Buffer::wave_type + 3, Multi_Buffer::mixed_type + 1
    };
    if (stereo_buffer->set_channel_count(chan_count, chan_types)) {
    } // TODO: handle errors

    // Volume Level
    apply_effects();
    apply_volume();
}

void GB::gbSoundSetDeclicking(bool enable)
{
    if (declicking != enable) {
        declicking = enable;
        if (gb_apu) {
            // Can't change sound hardware mode without resetting APU, so save/load
            // state around mode change
            gb_apu_state_t saved;
            gb_apu->save_state(&saved);
            reset_apu();
            if (gb_apu->load_state(saved)) {
            } // ignore error
        }
    }
}

bool GB::gbSoundGetDeclicking()
{
    return declicking;
}

void GB::gbSoundReset()
{
    SOUND_CLOCK_TICKS = 35112;

    gb_remake_stereo_buffer();
    reset_apu();

    // The sound pause is the player's emulator's.
    if (emuIsMain)
        soundPaused = 1;

    // Power the APU on first. If we don't, all subsequent writes to
    // sound registers get dropped by the APU (Gb_Apu::write_register
    // gates non-status writes on the power bit), leaving NR50/NR51 at
    // zero after the eventual NR52 power-on triggers reset_regs().
    if (gbHardware & 0x4)
        gbSoundEvent(0, 0xff26, 0xf0);
    else
        gbSoundEvent(0, 0xff26, 0xf1);

    gbSoundEvent(0, 0xff10, 0x80);   // NR10  ch1 sweep (period=0, no shift)
    gbSoundEvent(0, 0xff11, 0xbf);   // NR11  ch1 duty=50%, length-load=63
    // With a boot ROM present the real one runs and leaves the hardware in
    // whatever state it actually produces, so there is nothing to fabricate.
    // Doing it anyway leaves channel 1 enabled at the frequency these writes
    // happen to set; the boot ROM's own NR12 write then lands on an enabled
    // channel and the zombie path lifts the volume back off zero, so it sings
    // at that frequency until the ding reprograms it.
    if (inBios || (gbHardware & 0x4)) {
        // SGB boot plays no ding: ch1 configured but never triggered.
        gbSoundEvent(0, 0xff12, 0xf3);   // NR12  ch1 envelope: init=$F, decay, period=3
        gbSoundEvent(0, 0xff13, 0xf3);   // NR13  ch1 freq low
        gbSoundEvent(0, 0xff14, 0x3f);   // NR14  ch1 freq hi/length-en
    } else {
        // The DMG boot ROM's ding leaves channel 1 *active* at $0100 —
        // NR52 reads $F1 (mooneye boot_hwio) — but fully decayed, i.e.
        // silent. Reproduce that exactly: trigger with initial volume
        // 15 / period 0, then a zombie NR12 write ($F8 -> $F3 flips the
        // direction bit) that lands the volume on 0 and freezes the
        // envelope. All writes happen at time 0, so nothing is audible.
        gbSoundEvent(0, 0xff12, 0xf8);   // NR12  vol=15, add, period=0
        gbSoundEvent(0, 0xff13, 0xf3);   // NR13  ch1 freq low
        gbSoundEvent(0, 0xff14, 0x87);   // NR14  trigger
        gbSoundEvent(0, 0xff12, 0xf3);   // NR12  zombie: volume -> 0
    }

    gbSoundEvent(0, 0xff16, 0x3f);   // NR21  ch2 duty=0, length-load=63
    gbSoundEvent(0, 0xff17, 0x00);   // NR22  ch2 envelope: off (DAC disabled)
    gbSoundEvent(0, 0xff19, 0x3f);   // NR24  ch2 freq hi/length-en (trigger bit cleared)

    gbSoundEvent(0, 0xff1a, 0x7f);   // NR30  ch3 DAC enable
    gbSoundEvent(0, 0xff1b, 0xff);   // NR31  ch3 length-load=255
    gbSoundEvent(0, 0xff1c, 0x9f);   // NR32  ch3 output level=mute
    gbSoundEvent(0, 0xff1e, 0x3f);   // NR34  ch3 freq hi/length-en (trigger bit cleared)

    gbSoundEvent(0, 0xff20, 0xff);   // NR41  ch4 length-load=63
    gbSoundEvent(0, 0xff21, 0x00);   // NR42  ch4 envelope: off (DAC disabled)
    gbSoundEvent(0, 0xff22, 0x00);   // NR43  ch4 polynomial counter
    gbSoundEvent(0, 0xff23, 0x3f);   // NR44  ch4 trigger/length-en (trigger bit cleared)

    gbSoundEvent(0, 0xff24, 0x77);   // NR50  master volume L=R=7 (max), Vin off
    gbSoundEvent(0, 0xff25, 0xf3);   // NR51  channel-to-terminal routing

    int addr = 0xff30;

    while (addr < 0xff40) {
        gbMemory[addr++] = 0x00;
        gbMemory[addr++] = 0xff;
    }
}

void GB::gbSoundSetSampleRate(long sampleRate)
{
    if (soundSampleRate != sampleRate) {
        if (systemCanChangeSoundQuality()) {
            soundShutdown();
            soundSampleRate = sampleRate;
            soundInit();
        } else {
            soundSampleRate = sampleRate;
        }

        gb_remake_stereo_buffer();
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

#ifndef __LIBRETRO__



enum {
    nr10 = 0,
    nr11,
    nr12,
    nr13,
    nr14,
    nr20,
    nr21,
    nr22,
    nr23,
    nr24,
    nr30,
    nr31,
    nr32,
    nr33,
    nr34,
    nr40,
    nr41,
    nr42,
    nr43,
    nr44,
    nr50,
    nr51,
    nr52
};

void GB::gbSoundReadGameOld(int version, gzFile gzFile)
{
    if (version == 11) {
        // Version 11 didn't save any state
        // TODO: same for version 10?
        state.apu.regs[nr50] = 0x77; // volume at max
        state.apu.regs[nr51] = 0xFF; // channels enabled
        state.apu.regs[nr52] = 0x80; // power on
        return;
    }

    // Load state
    utilReadData(gzFile, gbsound_format);

    if (version >= 11) // TODO: never executed; remove?
        utilReadData(gzFile, gbsound_format2);

    utilReadData(gzFile, gbsound_format3);

    int quality = 1;
    if (version >= 7)
        quality = utilReadInt(gzFile);

    gbSoundSetSampleRate(44100 / quality);

    // Convert to format Gb_Apu uses
    gb_apu_state_t& s = state.apu;

    // Only some registers are properly preserved
    static int const regs_to_copy[] = {
        nr10, nr11, nr12, nr21, nr22, nr30, nr32, nr42, nr43, nr50, nr51, nr52, -1
    };
    for (int i = 0; regs_to_copy[i] >= 0; i++)
        s.regs[regs_to_copy[i]] = gbMemory[0xFF10 + regs_to_copy[i]];

    memcpy(&s.regs[0x20], &gbMemory[0xFF30], 0x10); // wave
}
#endif // ! __LIBRETRO__


#ifndef __LIBRETRO__
void GB::gbSoundSaveGame(gzFile out)
{
    gb_apu->save_state(&state.apu);

    // Be sure areas for expansion get written as zero
    memset(dummy_state, 0, sizeof dummy_state);

    state.version = 1;
    utilWriteData(out, gb_state);
}

void GB::gbSoundReadGame(int version, gzFile in)
{
    // Prepare APU and default state
    reset_apu();
    gb_apu->save_state(&state.apu);

    if (version > 11)
        utilReadData(in, gb_state);
    else
        gbSoundReadGameOld(version, in);

    gb_apu->load_state(state.apu);
}
#endif // ! __LIBRETRO__

#ifdef __LIBRETRO__
void GB::gbSoundSaveGame(uint8_t*& out)
{
    gb_apu->save_state(&state.apu);

    // Be sure areas for expansion get written as zero
    memset(dummy_state, 0, sizeof dummy_state);

    state.version = 1;
    utilWriteDataMem(out, gb_state);
}

void GB::gbSoundReadGame(const uint8_t*& in)
{
    // Prepare APU and default state
    reset_apu();
    gb_apu->save_state(&state.apu);

    utilReadDataMem(in, gb_state);
    gb_apu->load_state(state.apu);
}
#endif // __LIBRETRO__

// The save state tables of gbSound.cpp: where each field is, in this object.
void GB::InitStateTables_gbSound()
{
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
        SKIP(int, soundVIN),
        SKIP(int, soundOn[0]),
        SKIP(int, soundATL[0]),
        SKIP(int, sound1Skip),
        SKIP(int, soundIndex[0]),
        SKIP(int, sound1Continue),
        SKIP(int, soundEnvelopeVolume[0]),
        SKIP(int, soundEnvelopeATL[0]),
        SKIP(int, sound1EnvelopeATLReload),
        SKIP(int, sound1EnvelopeUpDown),
        SKIP(int, sound1SweepATL),
        SKIP(int, sound1SweepATLReload),
        SKIP(int, sound1SweepSteps),
        SKIP(int, sound1SweepUpDown),
        SKIP(int, sound1SweepStep),
        SKIP(int, soundOn[1]),
        SKIP(int, soundATL[1]),
        SKIP(int, sound2Skip),
        SKIP(int, soundIndex[1]),
        SKIP(int, sound2Continue),
        SKIP(int, soundEnvelopeVolume[1]),
        SKIP(int, soundEnvelopeATL[1]),
        SKIP(int, sound2EnvelopeATLReload),
        SKIP(int, sound2EnvelopeUpDown),
        SKIP(int, soundOn[2]),
        SKIP(int, soundATL[2]),
        SKIP(int, sound3Skip),
        SKIP(int, soundIndex[2]),
        SKIP(int, sound3Continue),
        SKIP(int, sound3OutputLevel),
        SKIP(int, soundOn[3]),
        SKIP(int, soundATL[3]),
        SKIP(int, sound4Skip),
        SKIP(int, soundIndex[3]),
        SKIP(int, sound4Clock),
        SKIP(int, sound4ShiftRight),
        SKIP(int, sound4ShiftSkip),
        SKIP(int, sound4ShiftIndex),
        SKIP(int, sound4NSteps),
        SKIP(int, sound4CountDown),
        SKIP(int, sound4Continue),
        SKIP(int, soundEnvelopeVolume[2]),
        SKIP(int, soundEnvelopeATL[2]),
        SKIP(int, sound4EnvelopeATLReload),
        SKIP(int, sound4EnvelopeUpDown),
        SKIP(int, soundEnableFlag),
        { NULL, 0 }
        };
        static_assert(sizeof(table) <= sizeof(gbsound_format), "gbsound_format is too small");
        std::copy(std::begin(table), std::end(table), gbsound_format);
    }
    {
        const variable_desc table[] = {
        SKIP(int, sound1ATLreload),
        SKIP(int, freq1low),
        SKIP(int, freq1high),
        SKIP(int, sound2ATLreload),
        SKIP(int, freq2low),
        SKIP(int, freq2high),
        SKIP(int, sound3ATLreload),
        SKIP(int, freq3low),
        SKIP(int, freq3high),
        SKIP(int, sound4ATLreload),
        SKIP(int, freq4),
        { NULL, 0 }
        };
        static_assert(sizeof(table) <= sizeof(gbsound_format2), "gbsound_format2 is too small");
        std::copy(std::begin(table), std::end(table), gbsound_format2);
    }
    {
        const variable_desc table[] = {
        SKIP(uint8_t[2 * 735], soundBuffer),
        SKIP(uint8_t[2 * 735], soundBuffer),
        SKIP(uint16_t[735], soundFinalWave),
        { NULL, 0 }
        };
        static_assert(sizeof(table) <= sizeof(gbsound_format3), "gbsound_format3 is too small");
        std::copy(std::begin(table), std::end(table), gbsound_format3);
    }
    {
        const variable_desc table[] = {
        LOAD(int, state.version), 

    
        LOAD(uint8_t[0x40], state.apu.regs), 
        LOAD(int, state.apu.frame_time), 
        LOAD(int, state.apu.frame_phase), 

        LOAD(int, state.apu.sweep_freq), 
        LOAD(int, state.apu.sweep_delay), 
        LOAD(int, state.apu.sweep_enabled),
        LOAD(int, state.apu.sweep_neg), 
        LOAD(int, state.apu.noise_divider),
        LOAD(int, state.apu.wave_buf), 

        LOAD(int[4], state.apu.delay), 
        LOAD(int[4], state.apu.length_ctr),
        LOAD(int[4], state.apu.phase), 
        LOAD(int[4], state.apu.enabled), 

        LOAD(int[3], state.apu.env_delay), 
        LOAD(int[3], state.apu.env_volume),
        LOAD(int[3], state.apu.env_enabled),

    
    
        LOAD(int, state.apu.noise_mix_delay), 

        SKIP(int[12], room_for_expansion),

    
        LOAD(int, soundTicks),
        SKIP(int[15], room_for_expansion),

        { NULL, 0 }
        };
        static_assert(sizeof(table) <= sizeof(gb_state), "gb_state is too small");
        std::copy(std::begin(table), std::end(table), gb_state);
    }
}
