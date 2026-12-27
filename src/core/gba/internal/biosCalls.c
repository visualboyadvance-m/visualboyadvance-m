// What the built-in BIOS has as GBA code: the calls that call the game's own
// functions back, or whose functions the game can call (the music player's, and
// GetJumpList), those that wait for the link (MultiBoot), and what receives a
// game over the link cable without a cartridge. The rest of the calls are in
// gbaBios.cpp.
//
// The words are in biosCalls.h. To make it from this file:
//   tools/bioscalls.py (needs clang and lld)

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed char s8;
typedef signed short s16;

#define REG16(address) (*(volatile u16*)(address))
#define REG32(address) (*(volatile u32*)(address))
#define NOINLINE __attribute__((noinline))

// Calls that only this code makes (GBA::CPUSoftwareInterrupt()).
#define SWI_MIX "0x2B" // the samples of SoundDriverMain
#define SWI_SAMPLE_RATE "0x2C"

#define IDENT 0x68736D53u // "Smsh"; one more while it is in use

struct Player;
struct Track;
struct Channel;
typedef void (*Command)(struct Player*, struct Track*);

struct Tone {
    u8 type; // 7: a Game Boy channel, 0x40: a split keyboard, 0x80: drums
    u8 key;
    u8 length;
    u8 pan;
    u32 wave; // or the tones of a split keyboard or drums
    u32 envelope; // or which tone each key has
};

// The first 0x40 bytes are the direct sound channels' and the Game Boy ones'.
struct Channel {
    u8 status;
    u8 type;
    u8 right, left;
    u32 envelope;
    u8 key;
    u8 level[3];
    u16 echo;
    u16 unused0;
    // As in the track.
    u8 gate;
    u8 track_key;
    u8 velocity;
    u8 priority;
    u32 unused1[2];
    u8 unused2;
    u8 changed; // on a Game Boy channel, 1: the volume, 2: the pitch
    u8 length;
    u8 sweep;
    u32 frequency;
    u32 wave;
    u32 unused3;
    struct Track* track;
    struct Channel* previous;
    struct Channel* next;
    u32 unused4[2];
};

enum { kRunning = 0x80, kStarts = 0x40, kPitch = 0x0c, kVolume = 0x03 };
enum { kSounding = 0xc7, kRelease = 0x40 };

struct Track {
    u8 flags;
    u8 wait;
    u8 pattern_level;
    u8 repeats;
    u8 gate;
    u8 key;
    u8 velocity;
    u8 command; // for when only its operands follow
    s8 key_out; // what comes of the pitch
    u8 fine_out;
    s8 key_shift;
    s8 key_shift_x;
    s8 tune;
    u8 pitch_x;
    s8 bend;
    u8 bend_range;
    u8 right, left; // what comes of the volume
    u8 volume;
    u8 volume_x;
    s8 pan;
    s8 pan_x;
    s8 lfo_value;
    u8 modulation;
    u8 modulates; // 0: the pitch, 1: the volume, 2: the pan
    u8 lfo_speed;
    u8 lfo_phase;
    u8 lfo_delay;
    u8 lfo_delay_left;
    u8 priority;
    u16 echo;
    struct Channel* channels;
    struct Tone tone;
    u32 unused[4];
    const u8* at;
    const u8* patterns[3];
};

struct Song {
    u8 tracks;
    u8 blocks;
    u8 priority;
    u8 reverb;
    const struct Tone* tones;
    const u8* parts[1];
};

struct Player {
    const struct Song* song;
    u32 status; // the tracks that play, or bit 31: none
    u8 tracks;
    u8 priority;
    u8 command;
    u8 unused0;
    u32 clock;
    u32 unused1[2];
    u32 unused2;
    u16 tempo;
    u16 tempo_scale;
    u16 tempo_step;
    u16 tempo_count;
    u16 fade_every;
    u16 fade_count;
    u16 fade_volume;
    u16 unused3;
    struct Track* track;
    const struct Tone* tones;
    u32 ident;
    void (*next)(void*);
    void* next_argument;
};

struct Driver {
    u32 ident;
    u8 dma_count;
    u8 reverb;
    u8 channels;
    u8 volume;
    u8 unused0[8];
    u32 unused1[3];
    struct Channel* game_boy_channels;
    void (*players)(void*);
    void* players_argument;
    void (*game_boy)(void);
    void (*game_boy_off)(u32 channel);
    u32 (*game_boy_pitch)(u32 channel, u32 key, u32 fine);
    const Command* commands;
    void (*note)(u32 command, struct Player*, struct Track*);
    void (*pitch_changed)(struct Player*, struct Track*);
    u32 unused2[4];
    struct Channel channel[12];
};

_Static_assert(sizeof(struct Channel) == 0x40 && sizeof(struct Track) == 0x50
        && sizeof(struct Player) == 0x40 && sizeof(struct Driver) == 0x350,
    "as the games have them");

#define DRIVER (*(struct Driver* volatile*)0x03007ff0)

// In 96ths of a whole note: the waits, and the lengths of the notes.
static const u8 kTicks[49] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18,
    19, 20, 21, 22, 23, 24, 28, 30, 32, 36, 40, 42, 44, 48, 52, 54, 56, 60, 64, 66, 68, 72, 76, 78,
    80, 84, 88, 90, 92, 96 };

static u32 WavePitch(u32 wave, u32 key, u32 fine)
{
    register u32 r0 __asm__("r0") = wave;
    register u32 r1 __asm__("r1") = key;
    register u32 r2 __asm__("r2") = fine;
    __asm__ volatile("swi 0x1F" : "+r"(r0), "+r"(r1), "+r"(r2) : : "r3", "memory", "cc");
    return r0;
}

static void DriverMode(u32 mode)
{
    register u32 r0 __asm__("r0") = mode;
    __asm__ volatile("swi 0x1B" : "+r"(r0) : : "r1", "r2", "r3", "memory", "cc");
}

// ---- The functions of the list ----

NOINLINE void ClearBlock(void* block)
{
    u32* word = (u32*)block;
    for (u32 i = 0; i < 16; i++)
        *(volatile u32*)&word[i] = 0;
}

NOINLINE void Unlink(struct Channel* channel)
{
    struct Track* track = channel->track;
    if (!track)
        return;
    struct Channel* next = channel->next;
    struct Channel* previous = channel->previous;
    if (previous)
        previous->next = next;
    else
        track->channels = next;
    if (next)
        next->previous = previous;
    channel->track = 0;
}

NOINLINE void SampleRate(u32 rate)
{
    register u32 r0 __asm__("r0") = rate;
    __asm__ volatile("swi " SWI_SAMPLE_RATE : "+r"(r0) : : "r1", "r2", "r3", "memory", "cc");
}

NOINLINE void StopTrack(struct Player* player, struct Track* track)
{
    (void)player;
    if (!(track->flags & kRunning))
        return;
    for (struct Channel* channel = track->channels; channel; channel = channel->next) {
        if (channel->status) {
            const u32 game_boy = channel->type & 7;
            if (game_boy)
                DRIVER->game_boy_off(game_boy);
            channel->status = 0;
            channel->track = 0;
        }
    }
    track->channels = 0;
}

NOINLINE void Fade(struct Player* player)
{
    if (!player->fade_every || --player->fade_count)
        return;
    const s16 volume = (s16)(player->fade_volume -= 16);
    struct Track* track = player->track;
    if (volume > 0)
        player->fade_count = player->fade_every;
    for (u32 i = player->tracks; i; i--, track++) {
        if (volume <= 0) {
            StopTrack(player, track);
            track->flags = 0;
        } else if (track->flags & kRunning) {
            track->volume_x = (u8)((u32)volume >> 2);
            track->flags |= kVolume;
        }
    }
}

NOINLINE void VolumeAndPitch(struct Player* player, struct Track* track)
{
    const u32 flags = track->flags;
    if (flags & 1) {
        int volume = (track->volume * track->volume_x) >> 5;
        int pan = track->pan * 2 + track->pan_x;
        if (track->modulates == 1)
            volume += track->lfo_value;
        if (track->modulates == 2)
            pan += track->lfo_value;
        if (pan < -128)
            pan = -128;
        if (pan > 127)
            pan = 127;
        track->right = (u8)((u32)((pan + 128) * volume) >> 8);
        track->left = (u8)((u32)((127 - pan) * volume) >> 8);
    }
    if (flags & 4) {
        int pitch = track->bend * track->bend_range * 4 + track->tune * 4
            + (track->key_shift + track->key_shift_x) * 256 + track->pitch_x;
        if (track->modulates == 0)
            pitch += track->lfo_value * 16;
        track->key_out = (s8)(pitch >> 8);
        track->fine_out = (u8)pitch;
    }
    DRIVER->pitch_changed(player, track);
    track->flags &= ~5;
}

NOINLINE void CommandEnd(struct Player* player, struct Track* track)
{
    (void)player;
    for (struct Channel* channel = track->channels; channel; channel = channel->next) {
        if (channel->status & kSounding)
            channel->status |= kRelease;
        Unlink(channel);
    }
    track->flags = 0;
}

static u32 Operand(struct Track* track)
{
    return *track->at++;
}

static u32 Unaligned(const u8* at)
{
    return at[0] | at[1] << 8 | at[2] << 16 | (u32)at[3] << 24;
}

NOINLINE void CommandGoTo(struct Player* player, struct Track* track)
{
    (void)player;
    track->at = (const u8*)Unaligned(track->at);
}

NOINLINE void CommandPattern(struct Player* player, struct Track* track)
{
    const u32 level = track->pattern_level;
    if (level >= 3) {
        CommandEnd(player, track);
        return;
    }
    track->patterns[level] = track->at + 4;
    track->pattern_level = (u8)(level + 1);
    CommandGoTo(player, track);
}

NOINLINE void CommandPatternEnd(struct Player* player, struct Track* track)
{
    (void)player;
    if (track->pattern_level)
        track->at = track->patterns[--track->pattern_level];
}

NOINLINE void CommandRepeat(struct Player* player, struct Track* track)
{
    const u32 times = Operand(track);
    if (times) { // else for ever
        if (++track->repeats >= times) {
            track->repeats = 0;
            track->at += 4;
            return;
        }
    }
    CommandGoTo(player, track);
}

NOINLINE void CommandPriority(struct Player* player, struct Track* track)
{
    (void)player;
    track->priority = (u8)Operand(track);
}

NOINLINE void CommandTempo(struct Player* player, struct Track* track)
{
    const u32 tempo = Operand(track) * 2;
    player->tempo = (u16)tempo;
    player->tempo_step = (u16)((tempo * player->tempo_scale) >> 8);
}

NOINLINE void CommandKeyShift(struct Player* player, struct Track* track)
{
    (void)player;
    track->key_shift = (s8)Operand(track);
    track->flags |= kPitch;
}

NOINLINE void CommandTone(struct Player* player, struct Track* track)
{
    track->tone = player->tones[Operand(track)];
}

NOINLINE void CommandVolume(struct Player* player, struct Track* track)
{
    (void)player;
    track->volume = (u8)Operand(track);
    track->flags |= kVolume;
}

NOINLINE void CommandPan(struct Player* player, struct Track* track)
{
    (void)player;
    track->pan = (s8)(Operand(track) - 64);
    track->flags |= kVolume;
}

NOINLINE void CommandBend(struct Player* player, struct Track* track)
{
    (void)player;
    track->bend = (s8)(Operand(track) - 64);
    track->flags |= kPitch;
}

NOINLINE void CommandBendRange(struct Player* player, struct Track* track)
{
    (void)player;
    track->bend_range = (u8)Operand(track);
    track->flags |= kPitch;
}

NOINLINE void CommandLfoSpeed(struct Player* player, struct Track* track)
{
    (void)player;
    const u32 speed = Operand(track);
    track->lfo_speed = (u8)speed;
    if (!speed)
        track->lfo_value = 0;
}

NOINLINE void CommandLfoDelay(struct Player* player, struct Track* track)
{
    (void)player;
    track->lfo_delay = (u8)Operand(track);
}

NOINLINE void CommandModulation(struct Player* player, struct Track* track)
{
    (void)player;
    const u32 modulation = Operand(track);
    track->modulation = (u8)modulation;
    if (!modulation)
        track->lfo_value = 0;
}

NOINLINE void CommandModulates(struct Player* player, struct Track* track)
{
    (void)player;
    const u32 what = Operand(track);
    if (track->modulates != what) {
        track->modulates = (u8)what;
        track->flags |= kVolume | kPitch;
    }
}

NOINLINE void CommandTune(struct Player* player, struct Track* track)
{
    (void)player;
    track->tune = (s8)(Operand(track) - 64);
    track->flags |= kPitch;
}

NOINLINE void CommandPort(struct Player* player, struct Track* track)
{
    (void)player;
    volatile u8* port = (volatile u8*)0x04000060 + Operand(track);
    *port = (u8)Operand(track);
}

NOINLINE void CommandNoteEnd(struct Player* player, struct Track* track)
{
    (void)player;
    if (*track->at < 0x80)
        track->key = (u8)Operand(track);
    for (struct Channel* channel = track->channels; channel; channel = channel->next) {
        if ((channel->status & 0x83) && channel->track_key == track->key) {
            channel->status |= kRelease;
            return;
        }
    }
}

__attribute__((section(".at_list"), used)) const void* const kCommands[36] = {
    CommandEnd, CommandGoTo, CommandPattern, CommandPatternEnd, CommandRepeat, CommandEnd,
    CommandEnd, CommandEnd, CommandEnd, CommandPriority, CommandTempo, CommandKeyShift,
    CommandTone, CommandVolume, CommandPan, CommandBend, CommandBendRange, CommandLfoSpeed,
    CommandLfoDelay, CommandModulation, CommandModulates, CommandEnd, CommandEnd, CommandTune,
    CommandEnd, CommandEnd, CommandEnd, CommandPort, CommandEnd, CommandNoteEnd,
    // Not commands, but for the game to call.
    SampleRate, StopTrack, Fade, VolumeAndPitch, Unlink,
    ClearBlock
};

// ---- Notes ----

static void ChannelVolume(struct Channel* channel, const struct Track* track)
{
    channel->right = (u8)((track->right * channel->velocity) >> 7);
    channel->left = (u8)((track->left * channel->velocity) >> 7);
}

static void ChannelPitch(struct Channel* channel, const struct Track* track)
{
    int key = channel->key + track->key_out;
    if (key < 0)
        key = 0;
    const u32 game_boy = channel->type & 7;
    channel->frequency = game_boy
        ? DRIVER->game_boy_pitch(game_boy, (u32)key, track->fine_out)
        : WavePitch(channel->wave, (u32)key, track->fine_out);
}

// The channel for a note: one that is silent, else one that is on its way there,
// else the one that matters least, if that is less than the note does.
static struct Channel* PickChannel(struct Driver* driver, u32 game_boy, u32 priority,
    struct Track* track)
{
    if (game_boy) {
        struct Channel* channel = driver->game_boy_channels;
        if (!channel)
            return 0;
        channel += game_boy - 1;
        if (!(channel->status & kSounding) || (channel->status & kRelease)
            || channel->priority < priority
            || (channel->priority == priority && channel->track >= track))
            return channel;
        return 0;
    }
    struct Channel* best = 0;
    struct Track* best_track = track;
    u32 found_release = 0;
    struct Channel* channel = driver->channel;
    for (int i = driver->channels; i > 0; i--, channel++) {
        const u32 status = channel->status;
        if (!(status & kSounding))
            return channel;
        if (status & kRelease) {
            if (!found_release) {
                found_release = 1;
                priority = channel->priority;
                best_track = channel->track;
                best = channel;
                continue;
            }
        } else if (found_release) {
            continue;
        }
        if (channel->priority < priority) {
            priority = channel->priority;
            best_track = channel->track;
            best = channel;
        } else if (channel->priority == priority && channel->track >= best_track) {
            best_track = channel->track;
            best = channel;
        }
    }
    return best;
}

__attribute__((used)) void Note(u32 command, struct Player* player, struct Track* track)
{
    struct Driver* driver = DRIVER;
    track->gate = kTicks[command];
    if (*track->at < 0x80) {
        track->key = (u8)Operand(track);
        if (*track->at < 0x80) {
            track->velocity = (u8)Operand(track);
            if (*track->at < 0x80)
                track->gate = (u8)(track->gate + Operand(track));
        }
    }

    const struct Tone* tone = &track->tone;
    u32 key = track->key;
    if (tone->type & 0xc0) {
        const u32 drums = tone->type & 0x80;
        const u32 index = tone->type & 0x40 ? ((const u8*)tone->envelope)[key] : key;
        tone = (const struct Tone*)tone->wave + index;
        if (tone->type & 0xc0)
            return;
        if (drums) {
            if (tone->pan & 0x80) {
                track->pan_x = (s8)((tone->pan - 0xc0) * 2);
                track->flags |= kVolume;
            }
            key = tone->key;
        }
    }

    u32 priority = track->priority + player->priority;
    if (priority > 255)
        priority = 255;
    const u32 game_boy = tone->type & 7;
    struct Channel* channel = PickChannel(driver, game_boy, priority, track);
    if (!channel)
        return;
    Unlink(channel);
    channel->previous = 0;
    channel->next = track->channels;
    if (track->channels)
        track->channels->previous = channel;
    track->channels = channel;
    channel->track = track;

    track->lfo_delay_left = track->lfo_delay;
    if (track->lfo_delay) {
        track->lfo_phase = 0;
        track->lfo_value = 0;
    }
    VolumeAndPitch(player, track);

    channel->gate = track->gate;
    channel->track_key = track->key;
    channel->velocity = track->velocity;
    channel->priority = (u8)priority;
    channel->key = (u8)key;
    channel->type = tone->type;
    channel->wave = tone->wave;
    channel->envelope = tone->envelope;
    channel->echo = track->echo;
    ChannelVolume(channel, track);
    if (game_boy) {
        channel->length = tone->length;
        if (!(tone->pan & 0x80))
            channel->sweep = tone->pan;
    }
    ChannelPitch(channel, track);
    channel->status = 0x80;
    track->flags &= 0xf0;
}

// ---- The player ----

static void Lfo(struct Track* track)
{
    if (!track->lfo_speed || !track->modulation)
        return;
    if (track->lfo_delay_left) {
        track->lfo_delay_left--;
        return;
    }
    // A triangle, from -64 to 64, though the BIOS goes past that where a fast
    // one wraps around.
    const u32 phase = (u32)track->lfo_phase + track->lfo_speed;
    track->lfo_phase = (u8)phase;
    const int height = (s8)(phase - 64) < 0 ? (s8)phase : 128 - (int)phase;
    const s8 value = (s8)((track->modulation * height) >> 6);
    if (value != track->lfo_value) {
        track->lfo_value = value;
        track->flags |= track->modulates ? kVolume : kPitch;
    }
}

// A tick of a track.
static void Tick(struct Driver* driver, struct Player* player, struct Track* track)
{
    for (struct Channel* channel = track->channels; channel; channel = channel->next) {
        if (!(channel->status & kSounding))
            Unlink(channel);
        else if (channel->gate && !--channel->gate)
            channel->status |= kRelease;
    }
    if (track->flags & kStarts) {
        ClearBlock(track);
        track->flags = kRunning;
        track->bend_range = 2;
        track->volume_x = 64;
        track->lfo_speed = 22;
        track->tone.type = 1;
    }
    while (!track->wait) {
        u32 command = *track->at;
        if (command < 0x80) {
            command = track->command;
        } else {
            track->at++;
            if (command >= 0xbd)
                track->command = (u8)command;
        }
        if (command >= 0xcf) {
            driver->note(command - 0xcf, player, track);
        } else if (command > 0xb0) {
            player->command = (u8)(command - 0xb1);
            driver->commands[command - 0xb1](player, track);
            if (!track->flags)
                return;
        } else {
            track->wait = kTicks[command - 0x80];
        }
    }
    track->wait--;
    Lfo(track);
}

__attribute__((used)) void Play(void* argument)
{
    // When no track plays any more the BIOS takes r11 for the ones that do,
    // which it has not set: it is from the tick before, or from the call, where
    // it is the mode of the CPU. So a player goes on at the end of its song,
    // with nothing to play, and says that it plays.
    u32 left_over;
    __asm__ volatile("mov %0, r11" : "=r"(left_over));
    struct Player* player = (struct Player*)argument;
    if (player->ident != IDENT)
        return;
    player->ident++;
    if (player->next)
        player->next(player->next_argument);
    if (player->status >> 31)
        goto done;

    struct Driver* driver = DRIVER;
    Fade(player);
    u32 count = (u32)player->tempo_count + player->tempo_step;
    for (;;) {
        player->tempo_count = (u16)count;
        if (count < 150)
            break;
        u32 running = 0;
        struct Track* track = player->track;
        for (u32 i = 0; i < player->tracks; i++, track++) {
            if (track->flags & kRunning) {
                running |= 1u << i;
                Tick(driver, player, track);
            }
        }
        if (running)
            left_over = running;
        if (!left_over) {
            player->status = 0x80000000;
            goto done;
        }
        player->status = left_over;
        count = player->tempo_count - 150u;
    }

    struct Track* track = player->track;
    for (u32 i = player->tracks; i; i--, track++) {
        if (!(track->flags & kRunning) || !(track->flags & 0x0f))
            continue;
        VolumeAndPitch(player, track);
        for (struct Channel* channel = track->channels; channel; channel = channel->next) {
            if (!(channel->status & kSounding)) {
                Unlink(channel);
                continue;
            }
            if (track->flags & kVolume) {
                ChannelVolume(channel, track);
                if (channel->type & 7)
                    channel->changed |= 1;
            }
            if (track->flags & kPitch) {
                ChannelPitch(channel, track);
                if (channel->type & 7)
                    channel->changed |= 2;
            }
        }
        track->flags &= 0xf0;
    }
done:
    player->ident = IDENT;
}

// ---- The calls ----

// Play(), at the address where the GBA's BIOS has it.
void PlayInBios(void* player);

void MusicPlayerOpen(struct Player* player, struct Track* tracks, int count)
{
    if (count < 1)
        return;
    if (count > 16)
        count = 16;
    ClearBlock(player);
    player->track = tracks;
    player->tracks = (u8)count;
    player->status = 0x80000000;
    for (; count; count--, tracks++)
        tracks->flags = 0;
    struct Driver* driver = DRIVER;
    if (driver->ident != IDENT)
        return;
    driver->ident++;
    if (driver->players) {
        player->next = driver->players;
        player->next_argument = driver->players_argument;
        driver->players = 0; // not one without the other
    }
    driver->players_argument = player;
    driver->players = PlayInBios;
    driver->ident = IDENT;
    player->ident = IDENT;
}

void MusicPlayerStart(struct Player* player, const struct Song* song)
{
    if (player->ident != IDENT)
        return;
    player->ident++;
    player->status = 0;
    player->song = song;
    player->tones = song->tones;
    player->priority = song->priority;
    player->tempo = 150;
    player->tempo_step = 150;
    player->tempo_scale = 256;
    player->tempo_count = 0;
    player->fade_every = 0;
    struct Track* track = player->track;
    for (u32 i = 0; i < player->tracks; i++, track++) {
        StopTrack(player, track);
        track->flags = 0;
        if (i < song->tracks) {
            track->flags = kRunning | kStarts;
            track->at = song->parts[i];
        }
    }
    if (song->reverb & 0x80)
        DriverMode(song->reverb);
    player->ident = IDENT;
}

void MusicPlayerStop(struct Player* player)
{
    if (player->ident != IDENT)
        return;
    player->ident++;
    player->status |= 0x80000000;
    struct Track* track = player->track;
    for (u32 i = player->tracks; i; i--, track++)
        StopTrack(player, track);
    player->ident = IDENT;
}

void MusicPlayerContinue(struct Player* player)
{
    if (player->ident == IDENT)
        player->status &= 0x7fffffff;
}

void MusicPlayerFadeOut(struct Player* player, u32 every)
{
    if (player->ident != IDENT)
        return;
    player->fade_count = (u16)every;
    player->fade_every = (u16)every;
    player->fade_volume = 256;
}

void SoundDriverMain(void)
{
    struct Driver* driver = DRIVER;
    if (driver->ident != IDENT)
        return;
    driver->ident++;
    if (driver->players)
        driver->players(driver->players_argument);
    if (driver->game_boy)
        driver->game_boy();
    __asm__ volatile("swi " SWI_MIX : : : "r0", "r1", "r2", "r3", "memory", "cc");
    driver->ident = IDENT;
}

void SoundChannelClear(void)
{
    struct Driver* driver = DRIVER;
    if (driver->ident != IDENT)
        return;
    driver->ident++;
    for (u32 i = 0; i < 12; i++)
        driver->channel[i].status = 0;
    struct Channel* channel = driver->game_boy_channels;
    if (channel) {
        for (u32 i = 1; i <= 4; i++, channel++)
            driver->game_boy_off(i);
        channel->status = 0; // the BIOS only does it here, past the last
    }
    driver->ident = IDENT;
}

// ---- The link cable ----

#define SIODATA32 REG32(0x04000120)
#define SIOMULTI(n) REG16(0x04000120 + (n) * 2)
#define SIOCNT REG16(0x04000128)
#define SIOSEND REG16(0x0400012a)
#define RCNT REG16(0x04000134)
#define IF REG16(0x04000202)

// The game's header, which the game itself sends.
#define HEADER 0xc0u
#define PROGRAM 0x02000000u

#define CRC_START_MULTI 0xfff8u
#define CRC_MULTI 0xa517u
#define KEY_MULTI 0x6465646fu
#define CRC_START_NORMAL 0xc387u
#define CRC_NORMAL 0xc37bu
#define KEY_NORMAL 0x43202f2fu

static u32 Crc(u32 crc, u32 word, u32 polynomial)
{
    for (u32 i = 0; i < 32; i++) {
        const u32 bit = (crc ^ word) & 1;
        crc >>= 1;
        if (bit)
            crc ^= polynomial;
        word >>= 1;
    }
    return crc;
}

static u32 NextKey(u32 key)
{
    return key * 0x6f646573u + 1;
}

struct MultiBootParam {
    u32 state[5];
    u8 handshake;
    u8 padding0;
    u16 handshake_timeout;
    u8 probe_count;
    u8 client[3];
    u8 palette;
    u8 padding1;
    u8 clients; // bits 1 to 3
    u8 padding2;
    const u32* start;
    const u32* end;
    u8 padding3[16];
    u32 result[3];
};
_Static_assert(__builtin_offsetof(struct MultiBootParam, start) == 0x20
        && __builtin_offsetof(struct MultiBootParam, result) == 0x38,
    "as the games have it");

static void Delay(u32 rounds)
{
    while (rounds--)
        __asm__ volatile("");
}

static void Send(u32 mode, u32 value)
{
    Delay(150);
    if (mode == 1) {
        SIOSEND = (u16)value;
        SIOCNT = 0x2083;
    } else {
        SIODATA32 = value;
        SIOCNT = (u16)(0x1089 | mode);
    }
    while (SIOCNT & 0x80)
        ;
}

// What a client answered: 0 to 2.
static u32 Answer(u32 client)
{
    return SIOMULTI(client + 1);
}

// Whether each client answered with this.
static u32 AllAnswer(u32 clients, u32 value)
{
    for (u32 i = 0; i < 3; i++) {
        if ((clients >> i & 1) && Answer(i) != value)
            return 0;
    }
    return 1;
}

static u32 SendProgram(struct MultiBootParam* boot, u32 mode)
{
    const u32 multi = mode == 1;
    const u32* at = boot->start;
    const u32 length = ((u32)boot->end - (u32)at) & 0x3fff8;
    // Not from the BIOS, nor to use a DMA that could come in between.
    if ((((u32)boot >> 20) & 0xe8) != 0x20 || mode > 2 || !length || (u32)at < 0x02000000)
        return 0;
    if ((REG16(0x040000ba) | REG16(0x040000c6) | REG16(0x040000d2) | REG16(0x040000de)) & 0x8000)
        return 0;

    u32 clients = 1; // a normal link has one, in the word's high half
    u32 handshake = boot->handshake;
    if (multi) {
        clients = boot->clients >> 1 & 7;
        handshake = SIOMULTI(0) & 0xff;
    }
    for (u32 i = 0; i < 3; i++) {
        if ((clients >> i & 1) && Answer(i) >> 8 != 0x73)
            return 0;
    }

    u32 key = boot->palette | boot->client[0] << 8 | boot->client[1] << 16
        | (u32)boot->client[2] << 24;
    const u32 polynomial = multi ? CRC_MULTI : CRC_NORMAL;
    u32 crc = multi ? CRC_START_MULTI : CRC_START_NORMAL;

    Delay(0x3fff8); // 1/16 s
    Send(mode, (length >> 2) - 0x34);
    const u32 last = multi ? (Answer(0) & 0xff) << 8 | (Answer(1) & 0xff) << 16 | Answer(2) << 24
                           : (Answer(0) & 0xff) << 8 | 0xffff0000u;

    u32 address = PROGRAM + HEADER;
    for (u32 i = length >> 2; i; i--, at++) {
        const u32 word = *at;
        crc = Crc(crc, word, polynomial);
        key = NextKey(key);
        const u32 sent = word ^ key ^ -address ^ (multi ? KEY_MULTI : KEY_NORMAL);
        Send(mode, multi ? sent & 0xffff : sent);
        // They answer with where it goes.
        if (!AllAnswer(clients, address & 0xffff))
            return 0;
        if (multi) {
            Send(mode, sent >> 16);
            if (!AllAnswer(clients, (address + 2) & 0xffff))
                return 0;
        }
        address += 4;
    }

    // Until they are ready for the CRC.
    Send(mode, 0x65);
    if (!AllAnswer(clients, address & 0xffff))
        return 0;
    u32 ready;
    do {
        Send(mode, 0x65);
        ready = 1;
        for (u32 i = 0; i < 3; i++) {
            if (!(clients >> i & 1) || Answer(i) == 0x75)
                continue;
            if (Answer(i) != 0x74)
                return 0;
            ready = 0;
        }
    } while (!ready);
    Send(mode, 0x66);
    if (!AllAnswer(clients, 0x75))
        return 0;
    crc = Crc(crc, last | handshake, polynomial);
    Send(mode, crc);
    return AllAnswer(clients, crc);
}

u32 MultiBoot(struct MultiBootParam* boot, u32 mode)
{
    const u32 failed = !SendProgram(boot, mode);
    for (u32 i = 0; i < 5; i++)
        *(volatile u32*)&boot->state[i] = failed;
    for (u32 i = 0; i < 3; i++)
        boot->result[i] = failed;
    return failed;
}

// The next halfword from the first player, for which answer was left; 0x10000 if
// none came for some time.
static NOINLINE u32 Exchange(u32 answer)
{
    SIOSEND = (u16)answer;
    REG16(0x04000102) = 0;
    REG16(0x04000100) = 0;
    REG16(0x04000102) = 0x83;
    while (!(IF & 0x80)) {
        if (REG16(0x04000100) > 0x1100) // in 1024 cycles: 16 frames
            return 0x10000;
    }
    IF = 0x80;
    return SIOMULTI(0);
}

// A program from the first player. Comes back if that goes wrong.
static u32 ReceiveProgram(void)
{
    volatile u16* const header = (volatile u16*)PROGRAM;
    u32 got = Exchange(0);
    if (got >> 8 != 0x62)
        return 0;
    const u32 player = SIOCNT >> 4 & 3;
    if (!player)
        return 0;
    const u32 bit = 1u << player;

    do
        got = Exchange(0x7200 | bit);
    while (got >> 8 == 0x62);
    // The header, maybe more than once.
    while (got >> 8 == 0x61) {
        for (u32 i = 0; i < HEADER / 2; i++) {
            got = Exchange((HEADER / 2 - i) << 8 | bit);
            if (got >> 16)
                return 0;
            header[i] = (u16)got;
        }
        got = Exchange(bit);
        while (got >> 8 == 0x62)
            got = Exchange(0x7200 | bit);
    }

    // Random numbers, for the key and for the CRC.
    const u32 random = REG16(0x04000104);
    const u32 mine = random & 0xff;
    const u32 mine_last = random >> 8;
    u32 key = 0;
    if (got >> 8 != 0x63)
        return 0;
    do {
        key = (got & 0xff) | (SIOMULTI(1) & 0xff) << 8 | (SIOMULTI(2) & 0xff) << 16
            | (u32)SIOMULTI(3) << 24;
        got = Exchange(0x7300 | mine);
    } while (got >> 8 == 0x63);
    if (got >> 8 != 0x64)
        return 0;
    const u32 handshake = got & 0xff;
    if (((handshake - 0x11 - (key >> 8) - (key >> 16) - (key >> 24)) & 0xff) != 0)
        return 0;

    got = Exchange(0x7300 | mine_last);
    const u32 last = handshake | (SIOMULTI(1) & 0xff) << 8 | (SIOMULTI(2) & 0xff) << 16
        | (u32)SIOMULTI(3) << 24;
    const u32 length = got * 4 + 0xd0;
    if (length > 0x40000 - HEADER)
        return 0;
    u32 crc = CRC_START_MULTI;
    u32 address = PROGRAM + HEADER;
    for (u32 end = address + length; address != end; address += 4) {
        const u32 low = Exchange(address & 0xffff);
        const u32 high = Exchange((address + 2) & 0xffff);
        if ((low | high) >> 16)
            return 0;
        SIOSEND = (u16)(address + 4); // before the CRC, which takes some time
        key = NextKey(key);
        const u32 word = (low | high << 16) ^ key ^ -address ^ KEY_MULTI;
        REG32(address) = word;
        crc = Crc(crc, word, CRC_MULTI);
    }
    if (Exchange(address & 0xffff) != 0x65)
        return 0;
    do
        got = Exchange(0x75);
    while (got == 0x65);
    if (got != 0x66)
        return 0;
    crc = Crc(crc, last, CRC_MULTI);
    if (Exchange(crc) != crc)
        return 0;

    REG32(PROGRAM) = 0xea00002e; // b 0x020000c0
    *(volatile u8*)(PROGRAM + 0xc4) = 3; // how it was started: this link
    *(volatile u8*)(PROGRAM + 0xc5) = (u8)player;
    return 1;
}

// The GBA has no cartridge, and gets a program from the first player.
__attribute__((used)) void CableBoot(void)
{
    // The words on the screen, in mode 3: 160 by 8 pixels at 40, 76.
    static const u32 kPicture[40] = { PICTURE };
    REG16(0x04000000) = 0x0403;
    for (u32 y = 0; y < 8; y++) {
        for (u32 x = 0; x < 160; x++)
            REG16(0x06000000 + ((76 + y) * 240 + 40 + x) * 2)
                = kPicture[y * 5 + (x >> 5)] >> (31 - (x & 31)) & 1 ? 0x7fff : 0;
    }

    REG16(0x04000106) = 0x80; // a timer for the random numbers
    RCNT = 0;
    SIOCNT = 0x2000;
    SIOCNT = 0x6003;
    IF = 0x80;
    while (!ReceiveProgram())
        ;

    // Starts it, with everything but the program cleared.
    REG16(0x04000102) = 0;
    REG16(0x04000106) = 0;
    IF = 0x80;
    __asm__ volatile("movs r0, #0xde\n\t"
                     "swi 0x01\n\t" // RegisterRamReset
                     "ldr r1, =0x03007ffa\n\t"
                     "movs r0, #1\n\t" // to 0x02000000
                     "strb r0, [r1]\n\t"
                     "swi 0x00\n\t" // SoftReset
                     ".ltorg" : : : "r0", "r1", "r2", "r3", "memory", "cc");
}

// ---- What the emulator starts ----

// A call: as the BIOS does it, in system mode and with the caller's interrupts.
__asm__("        .section .entry, \"ax\"\n"
        "        .arm\n"
        "        .global Entry\n"
        "Entry:\n"
        "        stmfd   sp!, {r11, r12, lr}\n"
        "        ldrb    r12, [lr, #-2]\n"
        "        sub     r12, r12, #0x1c\n"
        "        adr     r11, calls\n"
        "        ldr     r12, [r11, r12, lsl #2]\n"
        "        mrs     r11, spsr\n"
        "        stmfd   sp!, {r11}\n"
        "        and     r11, r11, #0x80\n"
        "        orr     r11, r11, #0x1f\n"
        "        msr     cpsr_fc, r11\n"
        "        stmfd   sp!, {r2, lr}\n"
        "        mov     lr, pc\n"
        "        bx      r12\n"
        "        ldmfd   sp!, {r2, lr}\n"
        "        mov     r12, #0xd3\n"
        "        msr     cpsr_fc, r12\n"
        "        ldmfd   sp!, {r11}\n"
        "        msr     spsr_fc, r11\n"
        "        ldmfd   sp!, {r11, r12, lr}\n"
        "        movs    pc, lr\n"
        "calls:  .word   SoundDriverMain, 0, SoundChannelClear, 0\n"
        "        .word   MusicPlayerOpen, MusicPlayerStart, MusicPlayerStop\n"
        "        .word   MusicPlayerContinue, MusicPlayerFadeOut, MultiBoot\n"
        "        .global CableEntry\n"
        "CableEntry:\n"
        "        ldr     r12, =CableBoot\n"
        "        bx      r12\n"
        "        .ltorg\n"
        // Where the BIOS has them, as a game sees these in the driver's state.
        "        .thumb\n"
        "        .section .at_nothing, \"ax\"\n"
        "        bx      lr\n"
        "        .section .at_play, \"ax\"\n"
        "        .global PlayInBios\n"
        "        .thumb_func\n"
        "PlayInBios:\n"
        "        ldr     r3, =Play\n"
        "        bx      r3\n"
        "        .ltorg\n"
        "        .section .at_note, \"ax\"\n"
        "        ldr     r3, =Note\n"
        "        bx      r3\n"
        "        .ltorg\n"
        "        .text\n");
