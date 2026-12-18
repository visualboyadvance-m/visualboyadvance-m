#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <libretro.h>

#include "SoundRetro.h"
#include "libretro_core_options.h"
#include "scrc32.h"

#include "components/filters_agb/filters_agb.h"
#include "components/filters_cgb/filters_cgb.h"
#include "components/filters_interframe/interframe.h"
#include "core/base/check.h"
#include "core/base/null_sound_driver.h"
#include "core/base/system.h"
#include "core/base/file_util.h"
#include "core/base/sizes.h"
#include "core/gb/gb.h"
#include "core/gb/gbCheats.h"
#include "core/gb/gbGlobals.h"
#include "core/gb/gbMemory.h"
#include "core/gb/gbSound.h"
#include "core/gba/gbaCheats.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaRtc.h"
#include "core/gba/gbaSound.h"
#include "core/gba/gba.h"

#if __STDC_WANT_SECURE_LIB__
#define snprintf sprintf_s
#define vsnprintf vsprintf_s
#endif

#define FRAMERATE  (16777216.0 / 280896.0) // 59.73
#define SAMPLERATE 32768.0

#ifndef VBAM_VERSION
#define VBAM_VERSION "2.1.3"
#endif

GB& CurrentGB();
GBA& CurrentGBA();

static retro_log_printf_t log_cb;
static retro_video_refresh_t video_cb;
static retro_input_poll_t poll_cb;
static retro_input_state_t input_cb;
static retro_environment_t environ_cb;
static retro_set_rumble_state_t rumble_cb;
static retro_audio_sample_t audio_cb;
retro_audio_sample_batch_t audio_batch_cb;

// Optional libretro sensor interface — the host (RetroArch) hands us
// accel/gyro from the active controller (SDL+hidapi on desktop,
// platform sensor on mobile) when available. We probe for it on
// init; if missing, the analog-stick → tilt mapping below stays in
// charge and `g_sensor.get_sensor_input` won't be called.
static retro_sensor_interface g_sensor = { nullptr, nullptr };
static bool g_sensor_active = false;
static int g_sensor_port = 0;

static char retro_system_directory[2048];
static char biosfile[4096];
static bool can_dupe = false;

// core options
static bool option_useBios = false;
static bool option_colorizerHack = false;
static bool option_forceRTCenable = false;
static unsigned option_gbPalette = 0;
static bool option_lcdfilter = false;
static unsigned option_gbBorder = 0;

// filters
typedef void (*IFBFilterFunc)(uint8_t*, uint32_t, int, int);
static IFBFilterFunc ifb_filter_func = NULL;

static unsigned retropad_device[4] = {0};
static unsigned systemWidth = gbaWidth;
static unsigned systemHeight = gbaHeight;
static Emulator* core = NULL;
static IMAGE_TYPE type = IMAGE_UNKNOWN;
static bool libretro_supports_bitmasks = false;
static bool enable_variable_serialization_size;

// global vars
uint8_t  systemColorMap8[0x10000];
uint16_t systemColorMap16[0x10000];
uint32_t systemColorMap32[0x10000];
int RGB_LOW_BITS_MASK = 0x821; // used for 16bit inter-frame filters
int systemRedShift = 0;
int systemBlueShift = 0;
int systemGreenShift = 0;
int systemColorDepth = 32;
int systemVerbose = 0;
int systemFrameSkip = 0;
int systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
int emulating = 0;

static uint8_t* serializationBuffer = nullptr;
static const size_t serializationBufferSize = 2 * 1024 * 1024; // 2MB buffer

struct CoreOptions coreOptions;

#ifdef VBAM_ENABLE_DEBUGGER
void (*dbgOutput)(const char* s, uint32_t addr);
void (*dbgSignal)(int sig, int number);
#endif

#define GS555(x) (x | (x << 5) | (x << 10))
uint16_t systemGbPalette[24] = {
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0,
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0,
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0,
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0,
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0,
    GS555(0x1f), GS555(0x15), GS555(0x0c), 0
};

struct palettes_t {
    char        name[40];
    uint16_t    data[8];
};

static struct palettes_t defaultGBPalettes[] = {
    {
        "Standard",
        { 0x7FFF, 0x56B5, 0x318C, 0x0000, 0x7FFF, 0x56B5, 0x318C, 0x0000 },
    },
    {
        "Blue Sea",
        { 0x6200, 0x7E10, 0x7C10, 0x5000, 0x6200, 0x7E10, 0x7C10, 0x5000 },
    },
    {
        "Dark Night",
        { 0x4008, 0x4000, 0x2000, 0x2008, 0x4008, 0x4000, 0x2000, 0x2008 },
    },
    {
        "Green Forest",
        { 0x43F0, 0x03E0, 0x4200, 0x2200, 0x43F0, 0x03E0, 0x4200, 0x2200 },
    },
    {
        "Hot Desert",
        { 0x43FF, 0x03FF, 0x221F, 0x021F, 0x43FF, 0x03FF, 0x221F, 0x021F },
    },
    {
        "Pink Dreams",
        { 0x621F, 0x7E1F, 0x7C1F, 0x2010, 0x621F, 0x7E1F, 0x7C1F, 0x2010 },
    },
    {
        "Weird Colors",
        { 0x621F, 0x401F, 0x001F, 0x2010, 0x621F, 0x401F, 0x001F, 0x2010 },
    },
    {
        "Real GB Colors",
        { 0x1B8E, 0x02C0, 0x0DA0, 0x1140, 0x1B8E, 0x02C0, 0x0DA0, 0x1140 },
    },
    {
        "Real GB on GBASP Colors",
        { 0x7BDE, 0x5778, 0x5640, 0x0000, 0x7BDE, 0x529C, 0x2990, 0x0000 },
    }
};

static void set_gbPalette(void)
{
    if (type != IMAGE_GB)
        return;

    if (CurrentGB().gbCgbMode || CurrentGB().gbSgbMode)
        return;

    const uint16_t *pal = defaultGBPalettes[option_gbPalette].data;
    for (int i = 0; i < 8; i++) {
        uint16_t val = pal[i];
        CurrentGB().gbPalette[i] = val;
    }
}

static void* gb_rtcdata_prt(void)
{
    switch (CurrentGB().g_gbCartData.mapper_type()) {
    case gbCartData::MapperType::kMbc3:
        return &CurrentGB().gbDataMBC3.mapperSeconds;
    case gbCartData::MapperType::kTama5:
        return &CurrentGB().gbDataTAMA5.mapperSeconds;
    case gbCartData::MapperType::kHuC3:
        return &CurrentGB().gbRTCHuC3.mapperLastTime;
    case gbCartData::MapperType::kNone:
    case gbCartData::MapperType::kMbc1:
    case gbCartData::MapperType::kMbc2:
    case gbCartData::MapperType::kMbc5:
    case gbCartData::MapperType::kMbc6:
    case gbCartData::MapperType::kMbc7:
    case gbCartData::MapperType::kPocketCamera:
    case gbCartData::MapperType::kMmm01:
    case gbCartData::MapperType::kHuC1:
    case gbCartData::MapperType::kGameGenie:
    case gbCartData::MapperType::kGameShark:
    case gbCartData::MapperType::kUnknown:
        VBAM_NOTREACHED_RETURN(NULL);
    }
    VBAM_NOTREACHED_RETURN(NULL);
}

static size_t gb_rtcdata_size(void)
{
    switch (CurrentGB().g_gbCartData.mapper_type()) {
    case gbCartData::MapperType::kMbc3:
        return MBC3_RTC_DATA_SIZE;
    case gbCartData::MapperType::kTama5:
        return TAMA5_RTC_DATA_SIZE;
    case gbCartData::MapperType::kHuC3:
        return sizeof(CurrentGB().gbRTCHuC3.mapperLastTime);
    case gbCartData::MapperType::kNone:
    case gbCartData::MapperType::kMbc1:
    case gbCartData::MapperType::kMbc2:
    case gbCartData::MapperType::kMbc5:
    case gbCartData::MapperType::kMbc6:
    case gbCartData::MapperType::kMbc7:
    case gbCartData::MapperType::kPocketCamera:
    case gbCartData::MapperType::kMmm01:
    case gbCartData::MapperType::kHuC1:
    case gbCartData::MapperType::kGameGenie:
    case gbCartData::MapperType::kGameShark:
    case gbCartData::MapperType::kUnknown:
        VBAM_NOTREACHED();
    }
    return 0;
}

static void gbInitRTC(void)
{
    struct tm* lt;
    time_t rawtime;
    time(&rawtime);
    lt = localtime(&rawtime);

    switch (CurrentGB().g_gbCartData.mapper_type()) {
    case gbCartData::MapperType::kMbc3:
        CurrentGB().gbDataMBC3.mapperSeconds = lt->tm_sec;
        CurrentGB().gbDataMBC3.mapperMinutes = lt->tm_min;
        CurrentGB().gbDataMBC3.mapperHours = lt->tm_hour;
        CurrentGB().gbDataMBC3.mapperDays = lt->tm_yday & 255;
        CurrentGB().gbDataMBC3.mapperControl = (CurrentGB().gbDataMBC3.mapperControl & 0xfe) | (lt->tm_yday > 255 ? 1 : 0);
        CurrentGB().gbDataMBC3.mapperLastTime = rawtime;
        break;
    case gbCartData::MapperType::kTama5: {
        uint8_t gbDaysinMonth[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int days = lt->tm_yday + 365 * 3;
        CurrentGB().gbDataTAMA5.mapperSeconds = lt->tm_sec;
        CurrentGB().gbDataTAMA5.mapperMinutes = lt->tm_min;
        CurrentGB().gbDataTAMA5.mapperHours = lt->tm_hour;
        CurrentGB().gbDataTAMA5.mapperDays = 1;
        CurrentGB().gbDataTAMA5.mapperMonths = 1;
        CurrentGB().gbDataTAMA5.mapperYears = 1970;
        CurrentGB().gbDataTAMA5.mapperLastTime = rawtime;
        while (days) {
            CurrentGB().gbDataTAMA5.mapperDays++;
            days--;
                if (CurrentGB().gbDataTAMA5.mapperDays > gbDaysinMonth[CurrentGB().gbDataTAMA5.mapperMonths - 1]) {
                    CurrentGB().gbDataTAMA5.mapperDays = 1;
                    CurrentGB().gbDataTAMA5.mapperMonths++;
                    if (CurrentGB().gbDataTAMA5.mapperMonths > 12) {
                        CurrentGB().gbDataTAMA5.mapperMonths = 1;
                        CurrentGB().gbDataTAMA5.mapperYears++;
                        if ((CurrentGB().gbDataTAMA5.mapperYears & 3) == 0)
                            gbDaysinMonth[1] = 29;
                        else
                            gbDaysinMonth[1] = 28;
                    }
                }
            }
            CurrentGB().gbDataTAMA5.mapperControl = (CurrentGB().gbDataTAMA5.mapperControl & 0xfe) | (lt->tm_yday > 255 ? 1 : 0);
        }
        break;
    case gbCartData::MapperType::kHuC3:
        CurrentGB().gbRTCHuC3.mapperLastTime = rawtime;
        break;
    case gbCartData::MapperType::kNone:
    case gbCartData::MapperType::kMbc1:
    case gbCartData::MapperType::kMbc2:
    case gbCartData::MapperType::kMbc5:
    case gbCartData::MapperType::kMbc6:
    case gbCartData::MapperType::kMbc7:
    case gbCartData::MapperType::kPocketCamera:
    case gbCartData::MapperType::kMmm01:
    case gbCartData::MapperType::kHuC1:
    case gbCartData::MapperType::kGameGenie:
    case gbCartData::MapperType::kGameShark:
    case gbCartData::MapperType::kUnknown:
        VBAM_NOTREACHED();
    }
}

static bool gbUpdateGeometry = false;
static bool gbFullReInit = false;
static void geometry_changed() {
    struct retro_system_av_info avinfo;
    retro_get_system_av_info(&avinfo);
    if (!gbFullReInit)
        environ_cb(RETRO_ENVIRONMENT_SET_GEOMETRY, &avinfo);
    else
        environ_cb(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO, &avinfo);
}

static void SetGBBorder(unsigned val)
{
    switch (val) {
        case 0:
            gbFullReInit = ((systemWidth != kGBWidth) || (systemHeight != kGBHeight)) ? 1 : 0;
            systemWidth = CurrentGB().gbBorderLineSkip = kGBWidth;
            systemHeight = kGBHeight;
            CurrentGB().gbBorderColumnSkip = CurrentGB().gbBorderRowSkip = 0;
            break;
        case 1:
            gbFullReInit = ((systemWidth != kSGBWidth) || (systemHeight != kSGBHeight)) ? 1 : 0;
            systemWidth = CurrentGB().gbBorderLineSkip = kSGBWidth;
            systemHeight = kSGBHeight;
            CurrentGB().gbBorderColumnSkip = (kSGBWidth - kGBWidth) >> 1;
            CurrentGB().gbBorderRowSkip = (kSGBHeight - kGBHeight) >> 1;
            break;
    }
}

void* retro_get_memory_data(unsigned id)
{
    void *data = NULL;

    switch (type) {
    case IMAGE_GBA:
        switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            if ((coreOptions.saveType == GBA_SAVE_EEPROM) | (coreOptions.saveType == GBA_SAVE_EEPROM_SENSOR))
                data =  CurrentGBA().eepromData;
            else if ((coreOptions.saveType == GBA_SAVE_SRAM) | (coreOptions.saveType == GBA_SAVE_FLASH))
                data = CurrentGBA().flashSaveMemory;
            break;
        case RETRO_MEMORY_SYSTEM_RAM:
            data = CurrentGBA().g_workRAM;
            break;
        case RETRO_MEMORY_VIDEO_RAM:
            data = CurrentGBA().g_vram;
            break;
        }
        break;

    case IMAGE_GB:
        switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            if (CurrentGB().g_gbCartData.has_battery())
                data = CurrentGB().gbRam;
            break;
        case RETRO_MEMORY_SYSTEM_RAM:
            data = (CurrentGB().gbCgbMode ? CurrentGB().gbWram : (CurrentGB().gbMemory + 0xC000));
            break;
        case RETRO_MEMORY_VIDEO_RAM:
            data = (CurrentGB().gbCgbMode ? CurrentGB().gbVram : (CurrentGB().gbMemory + 0x8000));
            break;
        case RETRO_MEMORY_RTC:
            if (CurrentGB().g_gbCartData.has_rtc())
                data = gb_rtcdata_prt();
            break;
        }
        break;

    default: break;
    }
    return data;
}

size_t retro_get_memory_size(unsigned id)
{
    size_t size = 0;

    switch (type) {
    case IMAGE_GBA:
        switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            if ((coreOptions.saveType == GBA_SAVE_EEPROM) | (coreOptions.saveType == GBA_SAVE_EEPROM_SENSOR))
                size = CurrentGBA().eepromSize;
            else if (coreOptions.saveType == GBA_SAVE_FLASH)
                size = CurrentGBA().g_flashSize;
            else if (coreOptions.saveType == GBA_SAVE_SRAM)
                size = SIZE_SRAM;
            break;
        case RETRO_MEMORY_SYSTEM_RAM:
            size = SIZE_WRAM;
            break;
        case RETRO_MEMORY_VIDEO_RAM:
            size = SIZE_VRAM - 0x2000; // usuable g_vram is only 0x18000
            break;
        }
        break;

    case IMAGE_GB:
        switch (id) {
        case RETRO_MEMORY_SAVE_RAM:
            if (CurrentGB().g_gbCartData.has_battery())
                size = CurrentGB().g_gbCartData.ram_size();
            break;
        case RETRO_MEMORY_SYSTEM_RAM:
            size = CurrentGB().gbCgbMode ? 0x8000 : 0x2000;
            break;
        case RETRO_MEMORY_VIDEO_RAM:
            size = CurrentGB().gbCgbMode ? 0x4000 : 0x2000;
            break;
        case RETRO_MEMORY_RTC:
            if (CurrentGB().g_gbCartData.has_rtc())
                size = gb_rtcdata_size();
            break;
        }
        break;

    default: break;
    }
    return size;
}

unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

void retro_set_video_refresh(retro_video_refresh_t cb)
{
    video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
    audio_cb = cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
    audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb)
{
    poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb)
{
    input_cb = cb;
}

static void update_input_descriptors(void);

static struct retro_input_descriptor input_gba[] = {
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L,  "L" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R,  "R" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Solar Sensor (Darker)" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Solar Sensor (Lighter)" },
    { 0, 0, 0, 0, NULL },
};

static struct retro_input_descriptor input_gb[] = {
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 0, 0, 0, 0, NULL },
};

static struct retro_input_descriptor input_sgb[] = {
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo B" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo A" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "B" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "A" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo B" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo A" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "B" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "A" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo B" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo A" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 2, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT,  "D-Pad Left" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-Pad Up" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN,  "D-Pad Down" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-Pad Right" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A,  "B" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B,  "A" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X,  "Turbo B" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y,  "Turbo A" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_SELECT, "Select" },
    { 3, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_START, "Start" },
    { 0, 0, 0, 0, NULL },
};

static const struct retro_controller_description port_gba[] = {
    { "GBA Joypad", RETRO_DEVICE_JOYPAD },
    { NULL, 0 },
};

static const struct retro_controller_description port_gb[] = {
    { "GB Joypad", RETRO_DEVICE_JOYPAD },
    { NULL, 0 },
};

static const struct retro_controller_info ports_gba[] = {
    { port_gba, 1},
    { NULL, 0 }
};

static const struct retro_controller_info ports_gb[] = {
    { port_gb, 1},
    { NULL, 0 }
};

static const struct retro_controller_info ports_sgb[] = {
    { port_gb, 1},
    { port_gb, 1},
    { port_gb, 1},
    { port_gb, 1},
    { NULL, 0 }
};

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    if (port > 3) return;

    retropad_device[port] = device;
    log_cb(RETRO_LOG_INFO, "Controller %d device: %d\n", port + 1, device);
}

void retro_set_environment(retro_environment_t cb)
{
   environ_cb = cb;
   bool categoriesSupported;
   libretro_set_core_options(environ_cb, &categoriesSupported);
}

void retro_get_system_info(struct retro_system_info *info)
{
   info->need_fullpath = false;
   info->valid_extensions = "dmg|gb|gbc|cgb|sgb|gba";
#ifdef GIT_COMMIT
   info->library_version = VBAM_VERSION " " GIT_COMMIT;
#else
   info->library_version = VBAM_VERSION;
#endif
   info->library_name = "VBA-M";
   info->block_extract = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   double aspect = (3.0f / 2.0f);
   unsigned maxWidth  = gbaWidth;
   unsigned maxHeight = gbaHeight;

   if (type == IMAGE_GB) {
      aspect = !gbBorderOn ? (10.0 / 9.0) : (8.0 / 7.0);
      maxWidth = !gbBorderOn ? kGBWidth : kSGBWidth;
      maxHeight = !gbBorderOn ? kGBHeight : kSGBHeight;
   }

   info->geometry.base_width = systemWidth;
   info->geometry.base_height = systemHeight;
   info->geometry.max_width = maxWidth;
   info->geometry.max_height = maxHeight;
   info->geometry.aspect_ratio = static_cast<float>(aspect);
   info->timing.fps = FRAMERATE;
   info->timing.sample_rate = SAMPLERATE;
}

void retro_init(void)
{
    uint64_t serialization_quirks = RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE;
    // The libretro core uses a few different defaults.
    coreOptions.mirroringEnable = false;
    coreOptions.parseDebug = true;
    coreOptions.cheatsEnabled = 0;
    coreOptions.skipSaveGameBattery = 0;
    coreOptions.gbPrinterEnabled = 0;

    struct retro_log_callback log;
    struct retro_rumble_interface rumble;

    environ_cb(RETRO_ENVIRONMENT_GET_CAN_DUPE, &can_dupe);
    if (environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
       log_cb = log.log;
    else
       log_cb = NULL;

    const char* dir = NULL;
    if (environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
        snprintf(retro_system_directory, sizeof(retro_system_directory), "%s", dir);

#ifdef FRONTEND_SUPPORTS_BGR1555
    systemColorDepth = 16;
    systemRedShift = 0;
    systemGreenShift = 5;
    systemBlueShift = 10;
    enum retro_pixel_format rgb1555 = RETRO_PIXEL_FORMAT_0RGB1555;
    if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rgb1555) && log_cb)
        log_cb(RETRO_LOG_INFO, "Frontend supports BGR1555 - will use that instead of XRGB1555.\n");
#elif defined(FRONTEND_SUPPORTS_RGB565)
    systemColorDepth = 16;
    systemRedShift = 11;
    systemGreenShift = 6;
    systemBlueShift = 0;
    enum retro_pixel_format rgb565 = RETRO_PIXEL_FORMAT_RGB565;
    if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rgb565) && log_cb)
        log_cb(RETRO_LOG_INFO, "Frontend supports RGB565 - will use that instead of XRGB1555.\n");
#else
    systemColorDepth = 32;
    systemRedShift = 19;
    systemGreenShift = 11;
    systemBlueShift = 3;
    enum retro_pixel_format rgb8888 = RETRO_PIXEL_FORMAT_XRGB8888;
    if (environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &rgb8888) && log_cb)
        log_cb(RETRO_LOG_INFO, "Frontend supports XRGB8888 - will use that instead of XRGB1555.\n");
#endif

   bool yes = true;
   environ_cb(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS, &yes);

   if (environ_cb(RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE, &rumble))
      rumble_cb = rumble.set_rumble_state;
   else
      rumble_cb = NULL;

   // Probe for the host sensor interface — RetroArch hands us
   // accel/gyro from the active gamepad (SDL+hidapi on desktop, the
   // device's IMU on mobile). Enable accel + gyro on port 0; if
   // either fails, g_sensor_active stays false and we fall back to
   // the analog-stick mapping further down.
   g_sensor_active = false;
   g_sensor.set_sensor_state = nullptr;
   g_sensor.get_sensor_input = nullptr;
   if (environ_cb(RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE, &g_sensor) &&
       g_sensor.set_sensor_state && g_sensor.get_sensor_input) {
      const unsigned kSensorRate = 60;
      bool ok_a = g_sensor.set_sensor_state(g_sensor_port,
          RETRO_SENSOR_ACCELEROMETER_ENABLE, kSensorRate);
      bool ok_g = g_sensor.set_sensor_state(g_sensor_port,
          RETRO_SENSOR_GYROSCOPE_ENABLE, kSensorRate);
      g_sensor_active = ok_a || ok_g;
      if (g_sensor_active && log_cb) {
         log_cb(RETRO_LOG_INFO,
             "vbam: sensor interface acquired (accel=%s, gyro=%s)\n",
             ok_a ? "yes" : "no", ok_g ? "yes" : "no");
      }
   }

   if (environ_cb(RETRO_ENVIRONMENT_GET_INPUT_BITMASKS, NULL))
   {
      libretro_supports_bitmasks = true;
      log_cb(RETRO_LOG_INFO, "SET_SUPPORT_INPUT_BITMASK: yes\n");
   }
   if (environ_cb(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS, &serialization_quirks) &&
       (serialization_quirks & RETRO_SERIALIZATION_QUIRK_FRONT_VARIABLE_SIZE))
      enable_variable_serialization_size = true;
}

static const char *gbGetCartridgeType(void)
{
    const char *cart_type = "Unknown";

    switch (CurrentGB().g_gbCartData.mapper_flag()) {
    case 0x00:
        cart_type = "ROM";
        break;
    case 0x01:
        cart_type = "ROM+MBC1";
        break;
    case 0x02:
        cart_type = "ROM+MBC1+RAM";
        break;
    case 0x03:
        cart_type = "ROM+MBC1+RAM+BATTERY";
        break;
    case 0x05:
        cart_type = "ROM+MBC2";
        break;
    case 0x06:
        cart_type = "ROM+MBC2+BATTERY";
        break;
    case 0x0b:
        cart_type = "ROM+MMM01";
        break;
    case 0x0c:
        cart_type = "ROM+MMM01+RAM";
        break;
    case 0x0d:
        cart_type = "ROM+MMM01+RAM+BATTERY";
        break;
    case 0x0f:
        cart_type = "ROM+MBC3+TIMER+BATTERY";
        break;
    case 0x10:
        cart_type = "ROM+MBC3+TIMER+RAM+BATTERY";
        break;
    case 0x11:
        cart_type = "ROM+MBC3";
        break;
    case 0x12:
        cart_type = "ROM+MBC3+RAM";
        break;
    case 0x13:
        cart_type = "ROM+MBC3+RAM+BATTERY";
        break;
    case 0x19:
        cart_type = "ROM+MBC5";
        break;
    case 0x1a:
        cart_type = "ROM+MBC5+RAM";
        break;
    case 0x1b:
        cart_type = "ROM+MBC5+RAM+BATTERY";
        break;
    case 0x1c:
        cart_type = "ROM+MBC5+RUMBLE";
        break;
    case 0x1d:
        cart_type = "ROM+MBC5+RUMBLE+RAM";
        break;
    case 0x1e:
        cart_type = "ROM+MBC5+RUMBLE+RAM+BATTERY";
        break;
    case 0x22:
        cart_type = "ROM+MBC7+BATTERY";
        break;
    case 0x55:
        cart_type = "GameGenie";
        break;
    case 0x56:
        cart_type = "GameShark V3.0";
        break;
    case 0xfc:
        cart_type = "ROM+POCKET CAMERA";
        break;
    case 0xfd:
        cart_type = "ROM+BANDAI TAMA5";
        break;
    case 0xfe:
        cart_type = "ROM+HuC-3";
        break;
    case 0xff:
        cart_type = "ROM+HuC-1";
        break;
    }

    return (cart_type);
}

static const char *gbGetSaveRamSize(void)
{
    const char *ram_size = "Unknown";

    switch (CurrentGB().g_gbCartData.ram_size()) {
    case 0:
        ram_size = "None";
        break;
    case k256B:
        ram_size = "256B";
        break;
    case k512B:
        ram_size = "512B";
        break;
    case k2KiB:
        ram_size = "2K";
        break;
    case k8KiB:
        ram_size = "8K";
        break;
    case k32KiB:
        ram_size = "32K";
        break;
    case k64KiB:
        ram_size = "64K";
        break;
    case k128KiB:
        ram_size = "128K";
        break;
    default:
        ram_size = "Unknown";
        break;
    }

    return (ram_size);
}

typedef struct {
    char romtitle[256];
    char romid[5];
    int saveSize; // also can override eeprom size
    int saveType;  // 0auto 1eeprom 2sram 3flash 4sensor+eeprom 5none
    int rtcEnabled;
    int mirroringEnabled;
    int useBios; // unused?
} ini_t;

static const ini_t gbaover[512] = {
    #include "gba-over.inc"
};

/* --------------------------------------------------------------
   RARE / NON-STANDARD IDENTIFIER CASES
   These games do NOT use the normal "SRAM_", "FLASH1M_", etc.
   signatures found in commercial GBA titles.
   They must be explicitly detected by name or unique byte strings.
   -------------------------------------------------------------- */
bool find_string(const uint8_t* buf, size_t size, const char* str) {
    if (!buf || !str) return false;

    size_t len = strlen(str);
    if (len == 0 || size < len) return false;

    // Build bad-character shift table
    size_t shift[256];
    for (size_t i = 0; i < 256; ++i) shift[i] = len;
    for (size_t i = 0; i < len - 1; ++i)
        shift[(unsigned char)str[i]] = len - 1 - i;

    size_t i = 0;
    while (i <= size - len) {
        size_t j = len - 1;
        while (j < len && buf[i + j] == (unsigned char)str[j])
            if (j-- == 0) return true; // found
        i += shift[buf[i + len - 1]];
    }

    return false;
}

static int romSize = 0;

static void load_image_preferences(void)
{
    const char *savetype[] = {
        "AUTO",
        "EEPROM",
        "SRAM",
        "FLASH",
        "SENSOR + EEPROM",
        "NONE"
    };

    bool found = false;
    int saveType = GBA_SAVE_AUTO;
    int saveSize = 0;
    bool hasRtc = false;
    bool hasRumble = false;
    char buffer[12 + 1];
    unsigned i = 0, found_no = 0;
    unsigned long romCrc32 = crc32(0, CurrentGBA().g_rom, romSize);

    coreOptions.saveType = GBA_SAVE_AUTO;
    CurrentGBA().g_flashSize = SIZE_FLASH1M;
    CurrentGBA().eepromSize = SIZE_EEPROM_512;
    coreOptions.rtcEnabled = false;
    coreOptions.mirroringEnable = false;

    log("File CRC32      : 0x%08X\n", romCrc32);

    buffer[0] = 0;
    for (i = 0; i < 12; i++) {
        if (CurrentGBA().g_rom[0xa0 + i] == 0)
            break;
        buffer[i] = CurrentGBA().g_rom[0xa0 + i];
    }

    buffer[i] = 0;
    log("Game Title      : %s\n", buffer);

    buffer[0] = CurrentGBA().g_rom[0xac];
    buffer[1] = CurrentGBA().g_rom[0xad];
    buffer[2] = CurrentGBA().g_rom[0xae];
    buffer[3] = CurrentGBA().g_rom[0xaf];
    buffer[4] = 0;
    log("Game Code       : %s\n", buffer);

    for (i = 0; i < 512; i++) {
        if (gbaover[i].romid[0] && !strcmp(gbaover[i].romid, buffer)) {
            found = true;
            found_no = i;
            break;
        }
    }

    if (found) {
        log("Found game in gba-over.ini\n");
        log("Name            : %s\n", gbaover[found_no].romtitle);

        saveType = gbaover[found_no].saveType;
        saveSize = gbaover[found_no].saveSize;
        hasRtc   = gbaover[found_no].rtcEnabled;

        if ((saveType != 5) && !saveSize) {
            if (saveType == GBA_SAVE_EEPROM || saveType == GBA_SAVE_EEPROM_SENSOR)
                saveSize = SIZE_EEPROM_512;
            if (saveType == GBA_SAVE_FLASH)
                saveSize = SIZE_FLASH512;
        }
    }

    /* --------------------------------------------------------------
       SHANTAE ADVANCE (PROTOTYPE)  —  VERY RARE CASE
       Does NOT contain standard save signatures, mostly detected to be
       using EEPROM.
       -------------------------------------------------------------- */
    if (find_string(CurrentGBA().g_rom, romSize, "Shantae Advance") ||
        find_string(CurrentGBA().g_rom, romSize, "Shantae") /* fallback */ )
    {
        saveType = GBA_SAVE_SRAM; /* SRAM */
    }
    
    // Autodetect save type is needed
    if (saveType == GBA_SAVE_AUTO) {
        log("Autodetecting save type...\n");
        // FLASH 1M Sanyo
        if (find_string(CurrentGBA().g_rom, romSize, "FLASH1M_"))
        {
            log("Found FLASH1M_\n");
            saveType = GBA_SAVE_FLASH;
            saveSize = SIZE_FLASH1M;
        } else
        
        // FLASH 512K Panasonic
        if (find_string(CurrentGBA().g_rom, romSize, "FLASH_") ||
            find_string(CurrentGBA().g_rom, romSize, "FLASH512_"))
        {
            log("Found FLASH512_\n");
            saveType = GBA_SAVE_FLASH;
            saveSize = SIZE_FLASH512;
        } else

        // EEPROM
        if (find_string(CurrentGBA().g_rom, romSize, "EEPROM_"))
        {
            log("Found EEPROM_ (8K default)\n");
            saveType = GBA_SAVE_EEPROM;
            saveSize = SIZE_EEPROM_8K; // set as default
        } else

        // SRAM
        if (find_string(CurrentGBA().g_rom, romSize, "SRAM_F") ||
            find_string(CurrentGBA().g_rom, romSize, "SRAM_"))
        {
            log("Found SRAM_\n");
            saveType = GBA_SAVE_SRAM;
        } else
        
        // no save type found
        {
            saveType = GBA_SAVE_NONE;
        }

        // RTC flag
        if (find_string(CurrentGBA().g_rom, romSize, "SIIRTC_V")) {
            log("Found RTC\n");
            hasRtc = true;
        }
    }

    switch (saveType) {
    case GBA_SAVE_SRAM:
        coreOptions.saveType = GBA_SAVE_SRAM;
        CurrentGBA().g_flashSize = SIZE_SRAM;
        break;
    case GBA_SAVE_FLASH:
        coreOptions.saveType = GBA_SAVE_FLASH;
        CurrentGBA().flashSetSize(saveSize);
        break;
    case GBA_SAVE_EEPROM:
    case GBA_SAVE_EEPROM_SENSOR:
        coreOptions.saveType = saveType;
        CurrentGBA().eepromSetSize(saveSize);
        break;
    case GBA_SAVE_NONE:
        coreOptions.saveType = GBA_SAVE_NONE;
        break;
    default:
    case GBA_SAVE_AUTO:
        coreOptions.saveType = GBA_SAVE_AUTO;
        break;
    }

    if (option_forceRTCenable)
        hasRtc = true;
    
    coreOptions.rtcEnabled = hasRtc;
    CurrentGBA().rtcEnable(coreOptions.rtcEnabled);

    // game code starting with 'R' or 'V' has rumble support
    if ((buffer[0] == 'R') || (buffer[0] == 'V')) hasRumble = true;
    CurrentGBA().rtcEnableRumble(!coreOptions.rtcEnabled && hasRumble);

    // gameID that starts with 'F' are classic/famicom games
    coreOptions.mirroringEnable = (buffer[0] == 'F') ? true : false;
    CurrentGBA().doMirroring(coreOptions.mirroringEnable);

    log("romSize         : %dKB\n", (romSize + 1023) / 1024);
    log("has RTC         : %s.\n", coreOptions.rtcEnabled ? "Yes" : "No");
    log("saveType        : %s.\n", savetype[coreOptions.saveType]);
    if (coreOptions.saveType == 3)
        log("flashSize       : %d.\n", CurrentGBA().g_flashSize);
    else if (coreOptions.saveType == 1)
        log("CurrentGBA().eepromSize      : %d.\n", CurrentGBA().eepromSize);
    log("mirroringEnable : %s.\n", coreOptions.mirroringEnable ? "Yes" : "No");
}

#ifdef _WIN32
static const char SLASH = '\\';
#else
static const char SLASH = '/';
#endif

static void gba_init(void)
{
    log("Loading VBA-M Core (GBA)...\n");

    load_image_preferences();
    soundSetSampleRate(static_cast<long>(SAMPLERATE));

    if (option_useBios) {
        snprintf(biosfile, sizeof(biosfile), "%s%c%s", retro_system_directory, SLASH, "gba_bios.bin");
        log("Loading bios: %s\n", biosfile);
    }
    CurrentGBA().CPUInit(biosfile, option_useBios);

    systemWidth = gbaWidth;
    systemHeight = gbaHeight;

    CurrentGBA().CPUReset();
}

static void gb_init(void)
{
    const char *biosname[] = {"gb_bios.bin", "gbc_bios.bin"};

    log("Loading VBA-M Core (GB/GBC)...\n");

    CurrentGB().gbGetHardwareType();

    CurrentGB().setColorizerHack(option_colorizerHack);

    // Disable bios loading when using Colorizer hack
    if (option_colorizerHack)
        option_useBios = false;

    // Load BIOS for the actual system being emulated
    // gbHardware: 1=GB, 2=GBC, 4=SGB/SGB2, 8=GBA
    // Only load BIOS for GB and GBC modes
    bool useBios = false;
    if (option_useBios && (CurrentGB().gbHardware == 1 || CurrentGB().gbHardware == 2)) {
        int biosIndex;
        if (CurrentGB().gbHardware == 2) {
            // Game Boy Color
            biosIndex = 1;  // gbc_bios.bin
        } else {
            // Game Boy
            biosIndex = 0;  // gb_bios.bin
        }
        snprintf(biosfile, sizeof(biosfile), "%s%c%s",
            retro_system_directory, SLASH, biosname[biosIndex]);
        log("Loading bios: %s\n", biosfile);
        useBios = true;
    }
    // For SGB/SGB2 (4) and GBA (8), no BIOS is loaded
    CurrentGB().gbCPUInit(biosfile, useBios);

    if (gbBorderOn) {
        systemWidth = CurrentGB().gbBorderLineSkip = kSGBWidth;
        systemHeight = kSGBHeight;
        CurrentGB().gbBorderColumnSkip = (kSGBWidth - kGBWidth) >> 1;
        CurrentGB().gbBorderRowSkip = (kSGBHeight - kGBHeight) >> 1;
    } else {
        systemWidth = CurrentGB().gbBorderLineSkip = kGBWidth;
        systemHeight = kGBHeight;
        CurrentGB().gbBorderColumnSkip = CurrentGB().gbBorderRowSkip = 0;
    }

    CurrentGB().gbSoundSetSampleRate(static_cast<long>(SAMPLERATE));
    CurrentGB().gbSoundSetDeclicking(1);

    CurrentGB().gbReset(); // also resets sound;
    set_gbPalette();

    log("Rom size       : %02x (%dK)\n", CurrentGB().g_gbCartData.rom_flag(), (romSize + 1023) / 1024);
    log("Cartridge type : %02x (%s)\n", CurrentGB().g_gbCartData.mapper_flag(), gbGetCartridgeType());
    log("Ram size       : %02x (%s)\n", CurrentGB().g_gbCartData.ram_flag(), gbGetSaveRamSize());
    log("CRC            : %02x (%02x)\n", CurrentGB().g_gbCartData.header_checksum(), CurrentGB().g_gbCartData.actual_header_checksum());
    log("Checksum       : %04x (%04x)\n", CurrentGB().g_gbCartData.global_checksum(), CurrentGB().g_gbCartData.actual_global_checksum());

    if (CurrentGB().g_gbCartData.has_battery())
        log("Game supports battery save ram.\n");
    if (CurrentGB().g_gbCartData.RequiresCGB())
        log("Game works on CGB only\n");
    else if (CurrentGB().g_gbCartData.SupportsCGB())
        log("Game supports GBC functions, GB compatible.\n");
    if (CurrentGB().g_gbCartData.sgb_support())
        log("Game supports SGB functions\n");
}

void retro_deinit(void)
{
    if (serializationBuffer) {
        free(serializationBuffer);
        serializationBuffer = nullptr;
    }
    
    emulating = 0;
    if (core)
        core->emuCleanUp();
    soundShutdown();
    libretro_supports_bitmasks = false;
}

void retro_reset(void)
{
    if (core)
        core->emuReset();
    set_gbPalette();
}

#define MAX_PLAYERS 4
#define MAX_BUTTONS 10
#define TURBO_BUTTONS 2
static bool option_turboEnable = false;
static unsigned option_turboDelay = 3;
static unsigned turbo_delay_counter[MAX_PLAYERS][TURBO_BUTTONS] = {{0}, {0}};
static const unsigned binds[MAX_BUTTONS] = {
    RETRO_DEVICE_ID_JOYPAD_A,
    RETRO_DEVICE_ID_JOYPAD_B,
    RETRO_DEVICE_ID_JOYPAD_SELECT,
    RETRO_DEVICE_ID_JOYPAD_START,
    RETRO_DEVICE_ID_JOYPAD_RIGHT,
    RETRO_DEVICE_ID_JOYPAD_LEFT,
    RETRO_DEVICE_ID_JOYPAD_UP,
    RETRO_DEVICE_ID_JOYPAD_DOWN,
    RETRO_DEVICE_ID_JOYPAD_R,
    RETRO_DEVICE_ID_JOYPAD_L
};

static const unsigned turbo_binds[TURBO_BUTTONS] = {
    RETRO_DEVICE_ID_JOYPAD_X,
    RETRO_DEVICE_ID_JOYPAD_Y
};

enum LayerMask {
    LAYER_BG0     = (0x100 << 0),
    LAYER_BG1     = (0x100 << 1),
    LAYER_BG2     = (0x100 << 2),
    LAYER_BG3     = (0x100 << 3),
    LAYER_OBJ     = (0x100 << 4),
    LAYER_WIN0    = (0x100 << 5),
    LAYER_WIN1    = (0x100 << 6),
    LAYER_OBJWIN  = (0x100 << 7)
};

enum SoundMask {
    SOUND_CH1_SQUARE1  = (1 << 0),
    SOUND_CH2_SQUARE2  = (1 << 1),
    SOUND_CH3_WAVE     = (1 << 2),
    SOUND_CH4_NOISE    = (1 << 3),
    SOUND_CH5_DIRECTA  = (1 << 8),
    SOUND_CH6_DIRECTB  = (1 << 9)
};

/* ================================
 * OPTION STRUCTS
 * ================================ */
struct LayerOption {
    const char *key;
    uint16_t mask;
};

struct SoundOption {
    const char *key;
    uint16_t mask;
};

/* ================================
 * OPTION TABLES
 * ================================ */
static const LayerOption layerOptions[] = {
    { "vbam_layer_1", LAYER_BG0 },
    { "vbam_layer_2", LAYER_BG1 },
    { "vbam_layer_3", LAYER_BG2 },
    { "vbam_layer_4", LAYER_BG3 },
    { "vbam_layer_5", LAYER_OBJ },
    { "vbam_layer_6", LAYER_WIN0 },
    { "vbam_layer_7", LAYER_WIN1 },
    { "vbam_layer_8", LAYER_OBJWIN }
};

static const SoundOption soundOptions[] = {
    { "vbam_sound_1", SOUND_CH1_SQUARE1 },
    { "vbam_sound_2", SOUND_CH2_SQUARE2 },
    { "vbam_sound_3", SOUND_CH3_WAVE },
    { "vbam_sound_4", SOUND_CH4_NOISE },
    { "vbam_sound_5", SOUND_CH5_DIRECTA },
    { "vbam_sound_6", SOUND_CH6_DIRECTB }
};

/* ================================
 * MAIN FUNCTION
 * ================================ */
static void systemUpdateSolarSensor(int level);
static uint8_t sensorDarkness = 0xE8;
static uint8_t sensorDarknessLevel = 0; // so we can adjust sensor from gamepad
static int option_analogDeadzone;
static int option_gyroSensitivity, option_tiltSensitivity;
static bool option_swapAnalogSticks;

static int color_mode = 0;
static int prev_color_mode = 0;
static float color_change = 0.0f;
static int gba_panel = kGbaFilterGba;
static int gbc_panel = kGbcFilterCgb;
static float prev_color_change = 0.0f;

static void ApplyLayerAndSoundSettings(void)
{
    struct retro_variable var = { NULL, NULL };

    /* --- LAYERS --- */
    uint16_t disabled_layers = 0; // all layers enabled
    for (int i = 0; i < (int)(sizeof(layerOptions)/sizeof(layerOptions[0])); i++) {
        var.key = layerOptions[i].key;
        var.value = NULL;

        if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value && var.value[0] == 'd') {
            disabled_layers |= layerOptions[i].mask;
        }
    }

    coreOptions.layerSettings = ~disabled_layers & 0xFF00;
    coreOptions.layerEnable   = CurrentGBA().DISPCNT & coreOptions.layerSettings;
    CurrentGBA().CPUUpdateRenderBuffers(false);

    /* --- SOUND --- */
    uint16_t sound_enabled = 0x3FF; /* assume all on by default */
    for (int i = 0; i < (int)(sizeof(soundOptions)/sizeof(soundOptions[0])); i++) {
        var.key = soundOptions[i].key;
        var.value = NULL;

        if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value && var.value[0] == 'd') {
            sound_enabled &= ~soundOptions[i].mask;
        }
    }

    // Write back into the emulator's sound control
    soundSetEnable(sound_enabled);
}

static void update_variables_gb(bool startup) {
    struct retro_variable var = { NULL, NULL };

    var.key = "vbam_showborders";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        unsigned val;
        if (strcmp(var.value, "disabled") == 0) {
            val = 0;
        } if (strcmp(var.value, "enabled") == 0) {
            val = 1;
        } else {
            val = 2;
        }

        if ((type == IMAGE_GB) && !startup) {
            if (option_gbBorder != val) {
                option_gbBorder = val;
                switch (val) {
                default:
                case 0:
                    gbBorderOn = false;
                    gbBorderAutomatic = false;
                    break;
                case 1:
                    gbBorderOn = true;
                    break;
                case 2:
                    gbBorderOn = false;
                    gbBorderAutomatic = true;
                    break;
                }
                SetGBBorder(gbBorderOn);
                gbUpdateGeometry = true;
            }
        }
    }

    var.key = "vbam_gbHardware";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value && startup) {
        if (strcmp(var.value, "auto") == 0)
            gbEmulatorType = 0;
        else if (strcmp(var.value, "gbc") == 0)
            gbEmulatorType = 1;
        else if (strcmp(var.value, "sgb") == 0)
            gbEmulatorType = 2;
        else if (strcmp(var.value, "gb") == 0)
            gbEmulatorType = 3;
        else if (strcmp(var.value, "gba") == 0)
            gbEmulatorType = 4;
        else if (strcmp(var.value, "sgb2") == 0)
            gbEmulatorType = 5;
    }

    var.key = "vbam_allowcolorizerhack";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_colorizerHack = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_gb_effects_enabled";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        gb_effects_config.enabled = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_gb_effects_echo_enabled";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        gb_effects_config.echo = atoi(var.value) / 10.0f;
    }
    
    var.key = "vbam_gb_effects_stereo_enabled";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        gb_effects_config.stereo = atoi(var.value) / 10.0f;
    }

    var.key = "vbam_gb_effects_surround_enabled";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        gb_effects_config.surround = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_palettes";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        unsigned lastpal = option_gbPalette;

        if (!strcmp(var.value, "black and white"))
            option_gbPalette = 0;
        else if (!strcmp(var.value, "blue sea"))
            option_gbPalette = 1;
        else if (!strcmp(var.value, "dark knight"))
            option_gbPalette = 2;
        else if (!strcmp(var.value, "green forest"))
            option_gbPalette = 3;
        else if (!strcmp(var.value, "hot desert"))
            option_gbPalette = 4;
        else if (!strcmp(var.value, "pink dreams"))
            option_gbPalette = 5;
        else if (!strcmp(var.value, "wierd colors"))
            option_gbPalette = 6;
        else if (!strcmp(var.value, "original gameboy"))
            option_gbPalette = 7;
        else if (!strcmp(var.value, "gba sp"))
            option_gbPalette = 8;

        if (lastpal != option_gbPalette)
            set_gbPalette();
    }
    char options[9][35] = {
        "vbam_showborders",
        "vbam_gbHardware",
        "vbam_allowcolorizerhack",
        "vbam_gb_effects_enabled",
        "vbam_gb_effects_echo_enabled",
        "vbam_gb_effects_stereo_enabled",
        "vbam_gb_effects_surround_enabled",
        "vbam_palettes",
        "vbam_gbcoloroption",
    };

    struct retro_core_option_display option_display_gb;
    option_display_gb.visible = (type == IMAGE_GB) ? true : false;
    size_t array_size = sizeof(options) / sizeof(options[0]);
    for (size_t i = 0; i < array_size; i++) {
        option_display_gb.key = options[i];
        environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display_gb);
    }
}

static void update_variables_gba() {
    struct retro_variable var = { NULL, NULL };

    var.key = "vbam_soundinterpolation";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        g_gbaSoundInterpolation = (bool)(!strcmp(var.value, "enabled"));
    }

    var.key = "vbam_soundfiltering";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        soundFiltering = static_cast<float>(atof(var.value) * 0.1);
    }

    var.key = "vbam_forceRTCenable";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_forceRTCenable = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_solarsensor";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        sensorDarknessLevel = static_cast<uint8_t>(atoi(var.value));
        systemUpdateSolarSensor(sensorDarknessLevel);
    }

    char options[4][35] = {
        "vbam_soundinterpolation",
        "vbam_soundfiltering",
        "vbam_forceRTCenable",
        "vbam_solarsensor",
    };

    struct retro_core_option_display option_display_gba;
    option_display_gba.visible = (type == IMAGE_GBA) ? true : false;
    size_t array_size = sizeof(options) / sizeof(options[0]);
    for (size_t i = 0; i < array_size; i++) {
        option_display_gba.key = options[i];
        environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY, &option_display_gba);
    }
}

static void update_variables(bool startup)
{
    struct retro_variable var = { NULL, NULL };

    ApplyLayerAndSoundSettings();
    update_variables_gb(startup);
    update_variables_gba();

    var.key = "vbam_usebios";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_useBios = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_turboenable";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_turboEnable = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_turbodelay";

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_turboDelay = atoi(var.value);
    }

    var.key = "vbam_astick_deadzone";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_analogDeadzone = (int)(atof(var.value) * 0.01 * 0x8000);
    }

    var.key = "vbam_tilt_sensitivity";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_tiltSensitivity = atoi(var.value);
    }

    var.key = "vbam_gyro_sensitivity";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_gyroSensitivity = atoi(var.value);
    }

    var.key = "vbam_swap_astick";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        option_swapAnalogSticks = (!strcmp(var.value, "enabled")) ? true : false;
    }

    var.key = "vbam_lcdfilter_type";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        prev_color_mode = color_mode;
        if (!strcmp(var.value, "sRGB"))
            color_mode = 0;
        else if (!strcmp(var.value, "DCI"))
            color_mode = 1;
        else if (!strcmp(var.value, "Rec2020"))
            color_mode = 2;
    }

    var.key = "vbam_color_change";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        prev_color_change = color_change;
        color_change = ((float)atoi(var.value)) / 100;
    }

    static const struct { const char* name; int value; } gba_panels[] = {
        { "GBA", kGbaFilterGba },
        { "GBASP Backlit", kGbaFilterGbaSpBacklit },
        { "Micro", kGbaFilterMicro },
        { "DS", kGbaFilterDs },
        { "DS-Lite", kGbaFilterDsLite },
        { "NSO", kGbaFilterNso },
    };
    static const struct { const char* name; int value; } gbc_panels[] = {
        { "GBC", kGbcFilterCgb },
        { "NSO", kGbcFilterNso },
    };

    int prev_gba_panel = gba_panel;
    int prev_gbc_panel = gbc_panel;

    var.key = "vbam_lcdfilter_gba_panel";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        for (size_t i = 0; i < sizeof(gba_panels) / sizeof(gba_panels[0]); i++) {
            if (!strcmp(var.value, gba_panels[i].name)) {
                gba_panel = gba_panels[i].value;
                break;
            }
        }
    }

    var.key = "vbam_lcdfilter_gbc_panel";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        for (size_t i = 0; i < sizeof(gbc_panels) / sizeof(gbc_panels[0]); i++) {
            if (!strcmp(var.value, gbc_panels[i].name)) {
                gbc_panel = gbc_panels[i].value;
                break;
            }
        }
    }

    bool panel_changed = (prev_gba_panel != gba_panel) || (prev_gbc_panel != gbc_panel);

    var.key = "vbam_lcdfilter";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        bool prev_lcdfilter = option_lcdfilter;
        option_lcdfilter = (!strcmp(var.value, "enabled")) ? true : false;
        if ((prev_color_change != color_change) || (prev_color_mode != color_mode) || panel_changed) {
            if (type == IMAGE_GBA) {
                gbafilter_set_params(color_mode, color_change, gba_panel);
            } else {
                gbcfilter_set_params(color_mode, color_change, gbc_panel);
            }
        }
        if ((prev_lcdfilter != option_lcdfilter) || (prev_color_change != color_change) || (prev_color_mode != color_mode) || panel_changed) {
            if (type == IMAGE_GBA) {
                gbafilter_update_colors_native(option_lcdfilter);
            } else {
                gbcfilter_update_colors_native(option_lcdfilter);
            }
        }
    }

    var.key = "vbam_interframeblending";
    var.value = NULL;

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value) {
        if (!strcmp(var.value, "smart"))
        {
            if (systemColorDepth == 16)
                ifb_filter_func = SmartIB;
            else
                ifb_filter_func = SmartIB32;
        }
        else if (!strcmp(var.value, "motion blur"))
        {
            if (systemColorDepth == 16)
                ifb_filter_func = MotionBlurIB;
            else
                ifb_filter_func = MotionBlurIB32;
        }
        else
            ifb_filter_func = NULL;
    }
    else
        ifb_filter_func = NULL;
}

// System analog stick range is -0x7fff to 0x7fff
// Implementation from mupen64plus-libretro
#include <math.h>

#define ROUND(x)    floor((x) + 0.5)
#define ASTICK_MAX  0x8000
static int analog_x, analog_y, analog_z;
static uint32_t input_buf[MAX_PLAYERS] = { 0 };

static void updateInput_MotionSensors(void)
{
    int16_t analog[3], astick_data[3];
    double scaled_range, radius, angle;
    unsigned tilt_retro_device_index =
        option_swapAnalogSticks ? RETRO_DEVICE_INDEX_ANALOG_LEFT : RETRO_DEVICE_INDEX_ANALOG_RIGHT;
    unsigned gyro_retro_device_index =
        option_swapAnalogSticks ? RETRO_DEVICE_INDEX_ANALOG_RIGHT : RETRO_DEVICE_INDEX_ANALOG_LEFT;

    // Tilt sensor section
    analog[0] = input_cb(0, RETRO_DEVICE_ANALOG,
        tilt_retro_device_index, RETRO_DEVICE_ID_ANALOG_X);
    analog[1] = input_cb(0, RETRO_DEVICE_ANALOG,
        tilt_retro_device_index, RETRO_DEVICE_ID_ANALOG_Y);

    // Convert cartesian coordinate analog stick to polar coordinates
    radius = sqrt(analog[0] * analog[0] + analog[1] * analog[1]);
    angle = atan2(analog[1], analog[0]);

    if (radius > option_analogDeadzone) {
        // Re-scale analog stick range to negate deadzone (makes slow movements possible)
        radius = (radius - option_analogDeadzone) *
            ((float)ASTICK_MAX/(ASTICK_MAX - option_analogDeadzone));
        // Tilt sensor range is from  from 1897 to 2197
        radius *= 150.0 / ASTICK_MAX * (option_tiltSensitivity / 100.0);
        // Convert back to cartesian coordinates
        astick_data[0] = +(int16_t)ROUND(radius * cos(angle));
        astick_data[1] = -(int16_t)ROUND(radius * sin(angle));
    } else
        astick_data[0] = astick_data[1] = 0;

    analog_x = astick_data[0];
    analog_y = astick_data[1];

    // Gyro sensor section
    analog[2] = input_cb(0, RETRO_DEVICE_ANALOG,
        gyro_retro_device_index, RETRO_DEVICE_ID_ANALOG_X);

    if ( analog[2] < -option_analogDeadzone ) {
        // Re-scale analog stick range
        scaled_range = (-analog[2] - option_analogDeadzone) *
            ((float)ASTICK_MAX / (ASTICK_MAX - option_analogDeadzone));
        // Gyro sensor range is +/- 1800
        scaled_range *= 1800.0 / ASTICK_MAX * (option_gyroSensitivity / 100.0);
        astick_data[2] = -(int16_t)ROUND(scaled_range);
    } else if ( analog[2] > option_analogDeadzone ) {
        scaled_range = (analog[2] - option_analogDeadzone) *
            ((float)ASTICK_MAX / (ASTICK_MAX - option_analogDeadzone));
        scaled_range *= (1800.0 / ASTICK_MAX * (option_gyroSensitivity / 100.0));
        astick_data[2] = +(int16_t)ROUND(scaled_range);
    } else
        astick_data[2] = 0;

    analog_z = astick_data[2];
}

// Update solar sensor level by gamepad buttons, default L2/R2
void updateInput_SolarSensor(void)
{
    static bool buttonpressed = false;

    if (buttonpressed) {
        buttonpressed = input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2) ||
            input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2);
    } else {
        if (input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2)) {
            sensorDarknessLevel++;
            if (sensorDarknessLevel > 10)
                sensorDarknessLevel = 10;
            systemUpdateSolarSensor(sensorDarknessLevel);
            buttonpressed = true;
        } else if (input_cb(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2)) {
            if (sensorDarknessLevel)
                sensorDarknessLevel--;
            systemUpdateSolarSensor(sensorDarknessLevel);
            buttonpressed = true;
        }
    }
}

// Update joypads
static void updateInput_Joypad(void)
{
    unsigned max_buttons = MAX_BUTTONS - ((type == IMAGE_GB) ? 2 : 0); // gb only has 8 buttons
    int16_t inbuf = 0;

    for (unsigned port = 0; port < MAX_PLAYERS; port++)
    {
        // Reset input states
        input_buf[port] = 0;

        if (retropad_device[port] == RETRO_DEVICE_JOYPAD) {
            if (libretro_supports_bitmasks)
                inbuf = input_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_MASK);
            else
            {
                for (int i = 0; i < (RETRO_DEVICE_ID_JOYPAD_R3 + 1); i++)
                    inbuf |= input_cb(port, RETRO_DEVICE_JOYPAD, 0, i) ? (1 << i) : 0;
            }

            for (unsigned button = 0; button < max_buttons; button++)
                input_buf[port] |= (inbuf & (1 << binds[button])) ? (1 << button) : 0;

            if (option_turboEnable) {
                /* Handle Turbo A & B buttons */
                for (unsigned tbutton = 0; tbutton < TURBO_BUTTONS; tbutton++) {
                    if (input_cb(port, RETRO_DEVICE_JOYPAD, 0, turbo_binds[tbutton])) {
                        if (!turbo_delay_counter[port][tbutton])
                            input_buf[port] |= 1 << tbutton;
                        turbo_delay_counter[port][tbutton]++;
                        if (turbo_delay_counter[port][tbutton] > option_turboDelay)
                            /* Reset the toggle if delay value is reached */
                            turbo_delay_counter[port][tbutton] = 0;
                    }
                    else
                        /* If the button is not pressed, just reset the toggle */
                        turbo_delay_counter[port][tbutton] = 0;
                }
            }
            // Do not allow opposing directions
            if ((input_buf[port] & 0x30) == 0x30)
                input_buf[port] &= ~(0x30);
            else if ((input_buf[port] & 0xC0) == 0xC0)
                input_buf[port] &= ~(0xC0);
        }
    }
}

static bool firstrun = true;
static unsigned has_frame;

void retro_run(void)
{
    bool updated = false;

    if (firstrun) {
        bool initRTC = false;
        firstrun = false;
        /* Check if GB game has RTC data. Has to be check here since this is where the data will be
         * available when using libretro api. */
        if ((type == IMAGE_GB) && CurrentGB().g_gbCartData.has_rtc()) {
            switch (CurrentGB().g_gbCartData.mapper_type()) {
            case gbCartData::MapperType::kMbc3:
                /* Check if any RTC has been loaded, zero value means nothing has been loaded. */
                if (!CurrentGB().gbDataMBC3.mapperLastTime)
                    initRTC = true;
                break;
            case gbCartData::MapperType::kTama5:
                if (!CurrentGB().gbDataTAMA5.mapperLastTime)
                    initRTC = true;
                break;
            case gbCartData::MapperType::kHuC3:
                if (!CurrentGB().gbRTCHuC3.mapperLastTime)
                    initRTC = true;
                break;
            case gbCartData::MapperType::kNone:
            case gbCartData::MapperType::kMbc1:
            case gbCartData::MapperType::kMbc2:
            case gbCartData::MapperType::kMbc5:
            case gbCartData::MapperType::kMbc6:
            case gbCartData::MapperType::kMbc7:
            case gbCartData::MapperType::kPocketCamera:
            case gbCartData::MapperType::kMmm01:
            case gbCartData::MapperType::kHuC1:
            case gbCartData::MapperType::kGameGenie:
            case gbCartData::MapperType::kGameShark:
            case gbCartData::MapperType::kUnknown:
                VBAM_NOTREACHED();
            }
            /* Initialize RTC using local time if needed */
            if (initRTC)
                gbInitRTC();
        }
    }

    if (environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
        update_variables(false);
    
    if (gbUpdateGeometry) {
        gbUpdateGeometry = false;
        geometry_changed();
    }

    poll_cb();

    updateInput_Joypad();
    updateInput_SolarSensor();
    updateInput_MotionSensors();

    has_frame = 0;

    while (!has_frame)
        core->emuMain(core->emuCount);
}

static unsigned serialize_size = 0;

size_t retro_serialize_size(void)
{
    if (!core)
        return 0;
    if (!serializationBuffer) {
        serializationBuffer = (uint8_t*)malloc(serializationBufferSize);
        if (!serializationBuffer) {
            return 0;
        }
    }
    if (enable_variable_serialization_size) {
        serialize_size = core->emuWriteState(serializationBuffer);
    }
    return serialize_size;
}

bool retro_serialize(void* data, size_t size)
{
    if (!core)
        return false;
    if (size == serialize_size)
        return core->emuWriteState((uint8_t*)data);
    if (enable_variable_serialization_size)
        return core->emuWriteState((uint8_t*)data);
    return false;
}

bool retro_unserialize(const void* data, [[maybe_unused]] size_t size)
{
    if (!core)
        return false;
    return core->emuReadState((uint8_t*)data);
}

void retro_cheat_reset(void)
{
    coreOptions.cheatsEnabled = 1;
    if (type == IMAGE_GBA)
        CurrentGBA().cheatsDeleteAll(false);
    else if (type == IMAGE_GB)
        CurrentGB().gbCheatRemoveAll();
}

#define ISHEXDEC \
    ((code[cursor] >= '0') && (code[cursor] <= '9')) || \
    ((code[cursor] >= 'a') && (code[cursor] <= 'f')) || \
    ((code[cursor] >= 'A') && (code[cursor] <= 'F')) || \
    (code[cursor] == '-') \

void retro_cheat_set(unsigned index, [[maybe_unused]] bool enabled, const char* code)
{
    // 2018-11-30 - retrowertz
    // added support GB/GBC multiline 6/9 digit Game Genie codes and Game Shark

    char name[128] = {0};
    unsigned cursor = 0;
    char *codeLine = NULL;
    size_t codeLineSize = strlen(code) + 5;
    int codePos = 0;
    int i = 0;

    codeLine = (char *)calloc(codeLineSize, sizeof(char));
    snprintf(name, sizeof(name), "cheat_%d", index);
    for (cursor = 0;; cursor++) {
        if (ISHEXDEC) {
            codeLine[codePos++] = static_cast<char>(toupper(code[cursor]));
        } else {
            switch (type) {
            case IMAGE_GB:
                if (codePos >= 7) {
                    if (codePos == 7 || codePos == 11) {
                        codeLine[codePos] = '\0';
                        if (CurrentGB().gbAddGgCheat(codeLine, name))
                            log("Cheat code added: '%s'\n", codeLine);
                    } else if (codePos == 8) {
                        codeLine[codePos] = '\0';
                        if (CurrentGB().gbAddGsCheat(codeLine, name))
                            log("Cheat code added: '%s'\n", codeLine);
                    } else {
                        codeLine[codePos] = '\0';
                        log("Invalid cheat code '%s'\n", codeLine);
                    }
                    codePos = 0;
                    memset(codeLine, 0, codeLineSize);
                }
                break;
            case IMAGE_GBA:
                if (codePos >= 12) {
                    if (codePos == 12 ) {
                        for (i = 0; i < 4 ; i++)
                            codeLine[codePos - i] = codeLine[(codePos - i) - 1];
                        codeLine[8] = ' ';
                        codeLine[13] = '\0';
                        CurrentGBA().cheatsAddCBACode(codeLine, name);
                        log("Cheat code added: '%s'\n", codeLine);
                    } else if (codePos == 16) {
                        codeLine[16] = '\0';
                        CurrentGBA().cheatsAddGSACode(codeLine, name, true);
                        log("Cheat code added: '%s'\n", codeLine);
                    } else {
                        codeLine[codePos] = '\0';
                        log("Invalid cheat code '%s'\n", codeLine);
                    }
                    codePos = 0;
                    memset(codeLine, 0, codeLineSize);
                }
                break;
            default: break;
            }
            if (!code[cursor])
                break;
        }
    }
    free(codeLine);
}

static void update_input_descriptors(void)
{
    if (type == IMAGE_GB) {
        if (CurrentGB().gbSgbMode) {
            environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports_sgb);
            environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, input_sgb);
        } else {
            environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports_gb);
            environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, input_gb);
        }
    } else if (type == IMAGE_GBA) {
        environ_cb(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO, (void*)ports_gba);
        environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, input_gba);
    }
}

bool retro_load_game(const struct retro_game_info *game)
{
   type = utilFindType((const char *)game->path);

   if (type == IMAGE_UNKNOWN) {
      log("Unsupported image %s!\n", game->path);
      return false;
   }

   gbcfilter_update_colors_native(option_lcdfilter);
   update_variables(true);
   soundInit();

   if (type == IMAGE_GBA) {
      romSize = CurrentGBA().CPULoadRomData((const char*)game->data, static_cast<int>(game->size));

      if (!romSize)
         return false;

      core = &CurrentGBA();

      gba_init();

      struct retro_memory_descriptor desc[11];
      memset(desc, 0, sizeof(desc));

      desc[0].start=0x03000000; desc[0].select=0xFF000000; desc[0].len=0x8000;    desc[0].ptr=CurrentGBA().g_internalRAM;//fast WRAM
      desc[1].start=0x02000000; desc[1].select=0xFF000000; desc[1].len=0x40000;   desc[1].ptr=CurrentGBA().g_workRAM;//slow WRAM
      /* TODO: if SRAM is flash, use start=0 addrspace="S" instead */
      desc[2].start=0x0E000000; desc[2].select=0;          desc[2].len=CurrentGBA().g_flashSize; desc[2].ptr=CurrentGBA().flashSaveMemory;//SRAM

      char ident = 0;
      memcpy(&ident, &CurrentGBA().g_rom[0xAC], 1);

      if (ident == 'M') {
         desc[3].start=0x08000000; desc[3].select=0;          desc[3].len=SIZE_ROM;  desc[3].ptr=CurrentGBA().g_rom;//ROM
         desc[3].flags=RETRO_MEMDESC_CONST;
         desc[4].start=0x0A000000; desc[4].select=0;          desc[4].len=SIZE_ROM;  desc[4].ptr=CurrentGBA().g_rom;//ROM mirror 1
         desc[4].flags=RETRO_MEMDESC_CONST;
         desc[5].start=0x0C000000; desc[5].select=0;          desc[5].len=SIZE_ROM;  desc[5].ptr=CurrentGBA().g_rom;//ROM mirror 2
         desc[5].flags=RETRO_MEMDESC_CONST;
      } else {
         desc[3].start=0x08000000; desc[3].select=0;          desc[3].len=romSize;   desc[3].ptr=CurrentGBA().g_rom;//ROM
         desc[3].flags=RETRO_MEMDESC_CONST;
         desc[4].start=0x0A000000; desc[4].select=0;          desc[4].len=romSize;   desc[4].ptr=CurrentGBA().g_rom;//ROM mirror 1
         desc[4].flags=RETRO_MEMDESC_CONST;
         desc[5].start=0x0C000000; desc[5].select=0;          desc[5].len=romSize;   desc[5].ptr=CurrentGBA().g_rom;//ROM mirror 2
         desc[5].flags=RETRO_MEMDESC_CONST;
      }

      desc[6].start=0x00000000; desc[6].select=0;          desc[6].len=0x4000;    desc[6].ptr=g_bios;//BIOS
      desc[6].flags=RETRO_MEMDESC_CONST;
      desc[7].start=0x06000000; desc[7].select=0xFF000000; desc[7].len=0x18000;   desc[7].ptr=CurrentGBA().g_vram;//VRAM
      desc[8].start=0x05000000; desc[8].select=0xFF000000; desc[8].len=0x400;     desc[8].ptr=CurrentGBA().g_paletteRAM;//palettes
      desc[9].start=0x07000000; desc[9].select=0xFF000000; desc[9].len=0x400;     desc[9].ptr=CurrentGBA().g_oam;//OAM
      desc[10].start=0x04000000;desc[10].select=0;         desc[10].len=0x400;    desc[10].ptr=CurrentGBA().g_ioMem;//bunch of registers

      struct retro_memory_map retromap = {
          desc,
          sizeof(desc)/sizeof(desc[0])
      };

      environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &retromap);
   }

   else if (type == IMAGE_GB) {
      if (!CurrentGB().gbLoadRomData((const char *)game->data, game->size))
         return false;

      romSize = static_cast<int>(game->size);

      core = &CurrentGB();

      gb_init();

      unsigned addr, i;
      struct retro_memory_descriptor desc[18];
      struct retro_memory_map retromap;

      memset(desc, 0, sizeof(desc));
      // the GB's memory is divided into 16 parts with 4096 bytes each == 65536
      // $FFFF        Interrupt Enable Flag
      // $FF80-$FFFE  Zero Page - 127 bytes
      // $FF00-$FF7F  Hardware I/O Registers
      // $FEA0-$FEFF  Unusable Memory
      // $FE00-$FE9F  OAM - Object Attribute Memory
      // $E000-$FDFF  Echo RAM - Reserved, Do Not Use
      // $D000-$DFFF  Internal RAM - Bank 1-7 (switchable - CGB only)
      // $C000-$CFFF  Internal RAM - Bank 0 (fixed)
      // $A000-$BFFF  Cartridge RAM (If Available)
      // $9C00-$9FFF  BG Map Data 2
      // $9800-$9BFF  BG Map Data 1
      // $8000-$97FF  Character RAM
      // $4000-$7FFF  Cartridge ROM - Switchable Banks 1-xx
      // $0150-$3FFF  Cartridge ROM - Bank 0 (fixed)
      // $0100-$014F  Cartridge Header Area
      // $0000-$00FF  Restart and Interrupt Vectors
      // http://gameboy.mongenel.com/dmg/asmmemmap.html
      for (addr = 0, i = 0; addr < 16; addr++) {
         if (addr == 13) continue;
         if (addr == 14) continue;
         if (addr == 12) {                               // WRAM, bank 0-1
            if (!CurrentGB().gbCgbMode) {                            // WRAM-GB
               if (!CurrentGB().gbMemory) continue;
               desc[i].ptr      = CurrentGB().gbMemory + 0xC000;
            } else {                                     // WRAM GBC
               if (!CurrentGB().gbWram) continue;
               desc[i].ptr      = CurrentGB().gbWram;
            }
            desc[i].start       = addr * 0x1000;
            desc[i].len         = 0x2000;
            i++;
            continue;
         } else {                                        // Everything else map
            if (CurrentGB().gbMemoryMap[addr]) {
               desc[i].ptr      = CurrentGB().gbMemoryMap[addr];
               desc[i].start    = addr * 0x1000;
               desc[i].len      = 0x1000;
               if (addr < 4)
                  desc[i].flags = RETRO_MEMDESC_CONST;
               i++;
            }
         }
      }

      if (CurrentGB().gbWram && CurrentGB().gbCgbMode) { // banks 2-7 of GBC work ram banks at $10000
         desc[i].ptr    = CurrentGB().gbWram;
         desc[i].offset = 0x2000;
         desc[i].start  = 0x10000;
         desc[i].select = 0xFFFFA000;
         desc[i].len    = 0x6000;
         i++;
      }

      retromap.descriptors = desc;
      retromap.num_descriptors = i;
      environ_cb(RETRO_ENVIRONMENT_SET_MEMORY_MAPS, &retromap);
   }

   if (!core)
       return false;

   update_input_descriptors();    // Initialize input descriptors and info
   update_variables(false);
   uint8_t* state_buf = (uint8_t*)malloc(2000080);
   serialize_size = core->emuWriteState(state_buf);
   free(state_buf);

   emulating = 1;

   return emulating;
}

bool retro_load_game_special(unsigned,  const struct retro_game_info *, size_t)
{
    return false;
}

void retro_unload_game(void)
{
}

unsigned retro_get_region(void)
{
    return RETRO_REGION_NTSC;
}

// system callbacks

namespace {
class RetroHost : public EmulatorHost {
public:
    void Message(int, const char* text) override {
        if (log_cb)
            log_cb(RETRO_LOG_INFO, "%s\n", text);
    }
    void Log(const char* text) override {
        if (log_cb)
            log_cb(RETRO_LOG_INFO, "%s", text);
    }
    bool CanChangeSoundQuality(void) override;
    void DrawScreen(void) override;
    void Frame(void) override;
    void GbBorderOn(void) override;
    uint32_t ReadJoypad(int which) override;
    int GetSensorX() override;
    int GetSensorY() override;
    int GetSensorZ() override;
    uint8_t GetSensorDarkness(void) override;
    void UpdateMotionSensor(void) override;
    void CartridgeRumble(bool e) override;
    void ScreenMessage(const char* msg) override;
    std::unique_ptr<SoundDriver> SoundInit(void) override;
};
}  // namespace

bool RetroHost::CanChangeSoundQuality(void)
{
    return true;
}

void RetroHost::DrawScreen(void)
{
    unsigned pitch = systemWidth * (systemColorDepth >> 3);
    
    if (ifb_filter_func)
        ifb_filter_func(g_pix, pitch, systemWidth, systemHeight);

    video_cb(g_pix, systemWidth, systemHeight, pitch);
}

void RetroHost::Frame(void)
{
    has_frame = 1;
}

void RetroHost::GbBorderOn(void)
{
    SetGBBorder(1);
    gbUpdateGeometry = true;
}

void systemMessage(const char* fmt, ...)
{
    char buffer[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, ap);
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "%s\n", buffer);
    va_end(ap);
}

uint32_t RetroHost::ReadJoypad(int which)
{
    if (which == -1)
        which = 0;
    return input_buf[which];
}

static void systemUpdateSolarSensor(int v)
{
    int value = 0;
    switch (v) {
    case 1:  value = 0x06; break;
    case 2:  value = 0x0E; break;
    case 3:  value = 0x18; break;
    case 4:  value = 0x20; break;
    case 5:  value = 0x28; break;
    case 6:  value = 0x38; break;
    case 7:  value = 0x48; break;
    case 8:  value = 0x60; break;
    case 9:  value = 0x78; break;
    case 10: value = 0x98; break;
    default: break;
    }

    sensorDarkness = static_cast<uint8_t>(0xE8 - value);
}

static int sensor_tilt[2], sensor_gyro;

int RetroHost::GetSensorX()
{
    return sensor_tilt[0];
}

int RetroHost::GetSensorY()
{
    return sensor_tilt[1];
}

int RetroHost::GetSensorZ()
{
    return sensor_gyro / 10;
}

uint8_t RetroHost::GetSensorDarkness(void)
{
    return sensorDarkness;
}

void RetroHost::UpdateMotionSensor(void)
{
    // Max ranges as set in VBAM
    static const int tilt_max    = 2197;
    static const int tilt_min    = 1897;
    static const int tilt_center = 2047;
    static const int gyro_thresh = 1800;

    if (!sensor_tilt[0])
        sensor_tilt[0] = tilt_center;

    if (!sensor_tilt[1])
        sensor_tilt[1] = tilt_center;

    // Prefer the host sensor interface (RetroArch's hidapi/SDL/IMU
    // bridge) when available — that's what real motion-aware games
    // expect. Falls through to the analog-stick mapping below if the
    // host doesn't have a sensor on this port or returned 0 for both
    // accel and gyro (controller without an IMU).
    if (g_sensor_active && g_sensor.get_sensor_input) {
        const float ax = g_sensor.get_sensor_input(g_sensor_port,
            RETRO_SENSOR_ACCELEROMETER_X);
        const float ay = g_sensor.get_sensor_input(g_sensor_port,
            RETRO_SENSOR_ACCELEROMETER_Y);
        const float gz = g_sensor.get_sensor_input(g_sensor_port,
            RETRO_SENSOR_GYROSCOPE_Y);
        // Same scaling used in core/base/sdl_motion.cpp so the feel
        // is consistent across frontends:
        //   1 g of gravity along X/Y → ±150 GBA tilt units
        //   1 rad/s of yaw          → ~68.75 GBA gyro units
        const float kAccelToTilt = 150.0f / 9.80665f;
        const float kGyroToZ     = 1800.0f /
            (1500.0f * 3.14159265f / 180.0f);

        if (ax != 0.0f || ay != 0.0f) {
            int tx = static_cast<int>(-ax * kAccelToTilt) + tilt_center;
            int ty = static_cast<int>(-ay * kAccelToTilt) + tilt_center;
            sensor_tilt[0] = (tx > tilt_max) ? tilt_max
                           : (tx < tilt_min) ? tilt_min : tx;
            sensor_tilt[1] = (ty > tilt_max) ? tilt_max
                           : (ty < tilt_min) ? tilt_min : ty;
        }
        if (gz != 0.0f) {
            int g = static_cast<int>(gz * kGyroToZ);
            sensor_gyro = (g > gyro_thresh) ? gyro_thresh
                        : (g < -gyro_thresh) ? -gyro_thresh : g;
        }
        // If the host returned exactly 0 for everything, drop through
        // to the analog-stick mapping so a sensor-less controller is
        // still usable.
        if (ax != 0.0f || ay != 0.0f || gz != 0.0f)
            return;
    }

    sensor_tilt[0] = (-analog_x) + tilt_center;
    if (sensor_tilt[0] > tilt_max)
        sensor_tilt[0] = tilt_max;
    else if (sensor_tilt[0] < tilt_min)
        sensor_tilt[0] = tilt_min;

    sensor_tilt[1] = analog_y + tilt_center;
    if (sensor_tilt[1] > tilt_max)
        sensor_tilt[1] = tilt_max;
    else if (sensor_tilt[1] < tilt_min)
        sensor_tilt[1] = tilt_min;

    sensor_gyro = analog_z;
    if (sensor_gyro > gyro_thresh)
        sensor_gyro = gyro_thresh;
    else if (sensor_gyro < -gyro_thresh)
        sensor_gyro = -gyro_thresh;
}

void RetroHost::CartridgeRumble(bool e)
{
    if (!rumble_cb)
        return;

    if (e) {
        rumble_cb(0, RETRO_RUMBLE_WEAK, 0xffff);
        rumble_cb(0, RETRO_RUMBLE_STRONG, 0xffff);
    } else {
        rumble_cb(0, RETRO_RUMBLE_WEAK, 0);
        rumble_cb(0, RETRO_RUMBLE_STRONG, 0);
    }
}

void RetroHost::ScreenMessage(const char* msg)
{
    if (log_cb)
        log_cb(RETRO_LOG_INFO, "%s\n", msg);
}

std::unique_ptr<SoundDriver> RetroHost::SoundInit(void)
{
    soundShutdown();
    struct retro_variable var = { "vbam_audio_driver", NULL };
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) &&
        var.value && strcmp(var.value, "null") == 0)
        return std::make_unique<NullSoundDriver>();
    return std::make_unique<SoundRetro>();
}

namespace {
RetroHost g_host_instance;
const bool g_host_registered = (SetEmulatorHost(&g_host_instance), true);
}  // namespace

GB& CurrentGB()
{
    static GB* gb = new GB(&g_host_instance);
    return *gb;
}

GBA& CurrentGBA()
{
    static GBA* gba = new GBA(&g_host_instance);
    return *gba;
}


