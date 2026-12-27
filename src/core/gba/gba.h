#ifndef VBAM_CORE_GBA_GBA_H_
#define VBAM_CORE_GBA_GBA_H_

#include <cstdint>
#include <ctime>
#include <vector>

#include "core/base/system.h"
#include "core/base/maybe_unused.h"
#if defined(__LIBRETRO__)
// zlib's, for the members that are not built for libretro.
typedef struct gzFile_s* gzFile;
#endif
#include "core/base/file_util.h"
#include "core/gba/gbaCheats.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaElf.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaScheduler.h"
#include "core/gba/gbaSound.h"

const uint64_t TICKS_PER_SECOND = 16777216;

#define SAVE_GAME_VERSION_1 1
#define SAVE_GAME_VERSION_2 2
#define SAVE_GAME_VERSION_3 3
#define SAVE_GAME_VERSION_4 4
#define SAVE_GAME_VERSION_5 5
#define SAVE_GAME_VERSION_6 6
#define SAVE_GAME_VERSION_7 7
#define SAVE_GAME_VERSION_8 8
#define SAVE_GAME_VERSION_9 9
#define SAVE_GAME_VERSION_10 10
#define SAVE_GAME_VERSION_11 11
#define SAVE_GAME_VERSION_12 12  // DMA3 video-capture latch
#define SAVE_GAME_VERSION_13 13  // timing state: scheduler, cycle counters
#define SAVE_GAME_VERSION SAVE_GAME_VERSION_13

#define gbaWidth  240
#define gbaHeight 160

enum {
    GBA_SAVE_AUTO = 0,
    GBA_SAVE_EEPROM,
    GBA_SAVE_SRAM,
    GBA_SAVE_FLASH,
    GBA_SAVE_EEPROM_SENSOR,
    GBA_SAVE_NONE
};

enum {
    SIZE_SRAM      = 32768,
    SIZE_FLASH512   = 65536,
    SIZE_FLASH1M   = 131072,
    SIZE_EEPROM_512 = 512,
    SIZE_EEPROM_8K = 8192
};

enum {
    SIZE_ROM   = 0x2000000,
    SIZE_BIOS  = 0x0004000,
    SIZE_IRAM  = 0x0008000,
    SIZE_WRAM  = 0x0040000,
    SIZE_PRAM  = 0x0000400,
    SIZE_VRAM  = 0x0020000,
    SIZE_OAM   = 0x0000400,
    SIZE_IOMEM = 0x0000400,
#ifndef __LIBRETRO__
    SIZE_PIX   = (4 * 241 * 162)
#else
    SIZE_PIX   = (4 * 240 * 160)
#endif
};

// The debugger's fields are there in every build: the map is part of the
// GBA object, whose layout must not depend on what the including code
// defines (the link helper has no debugger).
typedef struct {
    uint8_t* address;
    uint32_t mask;
    uint8_t* breakPoints;
    uint8_t* searchMatch;
    uint8_t* trace;
    uint32_t size;
} memoryMap;

typedef union {
    struct {
#ifdef WORDS_BIGENDIAN
        uint8_t B3;
        uint8_t B2;
        uint8_t B1;
        uint8_t B0;
#else
        uint8_t B0;
        uint8_t B1;
        uint8_t B2;
        uint8_t B3;
#endif
    } B;
    struct {
#ifdef WORDS_BIGENDIAN
        uint16_t W1;
        uint16_t W0;
#else
        uint16_t W0;
        uint16_t W1;
#endif
    } W;
#ifdef WORDS_BIGENDIAN
    volatile uint32_t I;
#else
    uint32_t I;
#endif
} reg_pair;

#ifndef NO_GBA_MAP
#endif






#ifdef VBAM_ENABLE_DEBUGGER




#endif








#ifdef __LIBRETRO__

#else

#endif








#ifdef PROFILING
#include "prof/prof.h"

#endif








enum MemoryRegion : uint8_t {
    REGION_BIOS     = 0x00,
    REGION_UNUSED   = 0x01,
    REGION_EWRAM    = 0x02,
    REGION_IWRAM    = 0x03,
    REGION_IO       = 0x04,
    REGION_PRAM     = 0x05,
    REGION_VRAM     = 0x06,
    REGION_OAM      = 0x07,
    REGION_ROM0     = 0x08,
    REGION_ROM0EX   = 0x09,
    REGION_ROM1     = 0x0A,
    REGION_ROM1EX   = 0x0B,
    REGION_ROM2     = 0x0C,
    REGION_ROM2EX   = 0x0D,
    REGION_SRAM     = 0x0E,
    REGION_SRAMEX   = 0x0F
};

#define R13_IRQ 18
#define R14_IRQ 19
#define SPSR_IRQ 20
#define R13_USR 26
#define R14_USR 27
#define R13_SVC 28
#define R14_SVC 29
#define SPSR_SVC 30
#define R13_ABT 31
#define R14_ABT 32
#define SPSR_ABT 33
#define R13_UND 34
#define R14_UND 35
#define SPSR_UND 36
#define R8_FIQ 37
#define R9_FIQ 38
#define R10_FIQ 39
#define R11_FIQ 40
#define R12_FIQ 41
#define R13_FIQ 42
#define R14_FIQ 43
#define SPSR_FIQ 44

// register definitions
#define COMM_SIODATA32_L 0x120 // Lower 16bit on Normal mode
#define COMM_SIODATA32_H 0x122 // Higher 16bit on Normal mode
#define COMM_SIOCNT 0x128
#define COMM_SIODATA8 0x12a // 8bit on Normal/UART mode, (up to 4x8bit with FIFO)
#define COMM_SIOMLT_SEND 0x12a // SIOMLT_SEND (16bit R/W) on MultiPlayer mode (local outgoing)
#define COMM_SIOMULTI0 0x120 // SIOMULTI0 (16bit) on MultiPlayer mode (Parent/Master)
#define COMM_SIOMULTI1 0x122 // SIOMULTI1 (16bit) on MultiPlayer mode (Child1/Slave1)
#define COMM_SIOMULTI2 0x124 // SIOMULTI2 (16bit) on MultiPlayer mode (Child2/Slave2)
#define COMM_SIOMULTI3 0x126 // SIOMULTI3 (16bit) on MultiPlayer mode (Child3/Slave3)
#define COMM_RCNT 0x134 // SIO Mode (4bit data) on GeneralPurpose mode
#define COMM_IR 0x136 // Infrared Register (16bit) 1bit data at a time(LED On/Off)?
#define COMM_JOYCNT 0x140
#define COMM_JOY_RECV_L 0x150 // Send/Receive 8bit Lower first then 8bit Higher
#define COMM_JOY_RECV_H 0x152
#define COMM_JOY_TRANS_L 0x154 // Send/Receive 8bit Lower first then 8bit Higher
#define COMM_JOY_TRANS_H 0x156
#define COMM_JOYSTAT 0x158 // Send/Receive 8bit lower only

#define JOYSTAT_RECV 2
#define JOYSTAT_SEND 8

// JOYCNT bits. gbaLink.h carries identical definitions for the link build;
// they live here too so the NO_LINK (libretro) build can share the JOY-bus
// register semantics in CPUUpdateRegister.
#define JOYCNT_RESET 1
#define JOYCNT_RECV_COMPLETE 2
#define JOYCNT_SEND_COMPLETE 4
#define JOYCNT_INT_ENABLE 0x40

/*
** An enumeration of all IO registers.
*/
enum ioRegs {
    IO_REG_START        = 0x0000,

    /* Video */

    IO_REG_DISPCNT      = 0x0000,
    IO_REG_GREENSWP     = 0x0002,
    IO_REG_DISPSTAT     = 0x0004,
    IO_REG_VCOUNT       = 0x0006,
    IO_REG_BG0CNT       = 0x0008,
    IO_REG_BG1CNT       = 0x000A,
    IO_REG_BG2CNT       = 0x000C,
    IO_REG_BG3CNT       = 0x000E,
    IO_REG_BG0HOFS      = 0x0010,
    IO_REG_BG0VOFS      = 0x0012,
    IO_REG_BG1HOFS      = 0x0014,
    IO_REG_BG1VOFS      = 0x0016,
    IO_REG_BG2HOFS      = 0x0018,
    IO_REG_BG2VOFS      = 0x001A,
    IO_REG_BG3HOFS      = 0x001C,
    IO_REG_BG3VOFS      = 0x001E,

    IO_REG_BG2PA        = 0x0020,
    IO_REG_BG2PB        = 0x0022,
    IO_REG_BG2PC        = 0x0024,
    IO_REG_BG2PD        = 0x0026,
    IO_REG_BG2X         = 0x0028,
    IO_REG_BG2X_L       = 0x0028,
    IO_REG_BG2X_H       = 0x002A,
    IO_REG_BG2Y         = 0x002C,
    IO_REG_BG2Y_L       = 0x002C,
    IO_REG_BG2Y_H       = 0x002E,
    IO_REG_BG3PA        = 0x0030,
    IO_REG_BG3PB        = 0x0032,
    IO_REG_BG3PC        = 0x0034,
    IO_REG_BG3PD        = 0x0036,
    IO_REG_BG3X         = 0x0038,
    IO_REG_BG3X_L       = 0x0038,
    IO_REG_BG3X_H       = 0x003A,
    IO_REG_BG3Y         = 0x003C,
    IO_REG_BG3Y_L       = 0x003C,
    IO_REG_BG3Y_H       = 0x003E,

    IO_REG_WIN0H        = 0x0040,
    IO_REG_WIN1H        = 0x0042,
    IO_REG_WIN0V        = 0x0044,
    IO_REG_WIN1V        = 0x0046,
    IO_REG_WININ        = 0x0048,
    IO_REG_WINOUT       = 0x004A,
    IO_REG_MOSAIC       = 0x004C,
    IO_REG_BLDCNT       = 0x0050, // BLDMOD
    IO_REG_BLDALPHA     = 0x0052, // COLEV
    IO_REG_BLDY         = 0x0054, // COLY

    /* Sound */

    IO_REG_SOUND1CNT_L  = 0x0060,
    IO_REG_SOUND1CNT_H  = 0x0062,
    IO_REG_SOUND1CNT_X  = 0x0064,
    IO_REG_SOUND2CNT_L  = 0x0068,
    IO_REG_SOUND2CNT_H  = 0x006C,
    IO_REG_SOUND3CNT_L  = 0x0070,
    IO_REG_SOUND3CNT_H  = 0x0072,
    IO_REG_SOUND3CNT_X  = 0x0074,
    IO_REG_SOUND4CNT_L  = 0x0078,
    IO_REG_SOUND4CNT_H  = 0x007C,
    IO_REG_SOUNDCNT_L   = 0x0080,
    IO_REG_SOUNDCNT_H   = 0x0082,
    IO_REG_SOUNDCNT_X   = 0x0084,
    IO_REG_SOUNDBIAS    = 0x0088,
    IO_REG_WAVE_RAM0_L  = 0x0090,
    IO_REG_WAVE_RAM0_H  = 0x0092,
    IO_REG_WAVE_RAM1_L  = 0x0094,
    IO_REG_WAVE_RAM1_H  = 0x0096,
    IO_REG_WAVE_RAM2_L  = 0x0098,
    IO_REG_WAVE_RAM2_H  = 0x009A,
    IO_REG_WAVE_RAM3_L  = 0x009C,
    IO_REG_WAVE_RAM3_H  = 0x009E,
    IO_REG_FIFO_A_L     = 0x00A0,
    IO_REG_FIFO_A_H     = 0x00A2,
    IO_REG_FIFO_B_L     = 0x00A4,
    IO_REG_FIFO_B_H     = 0x00A6,

    /* DMA Transfer Channels */

    IO_REG_DMA0SAD      = 0x00B0,
    IO_REG_DMA0SAD_L    = 0x00B0,
    IO_REG_DMA0SAD_H    = 0x00B2,
    IO_REG_DMA0DAD      = 0x00B4,
    IO_REG_DMA0DAD_L    = 0x00B4,
    IO_REG_DMA0DAD_H    = 0x00B6,
    IO_REG_DMA0CNT      = 0x00B8,
    IO_REG_DMA0CTL      = 0x00BA,

    IO_REG_DMA1SAD      = 0x00BC,
    IO_REG_DMA1SAD_L    = 0x00BC,
    IO_REG_DMA1SAD_H    = 0x00BE,
    IO_REG_DMA1DAD      = 0x00C0,
    IO_REG_DMA1DAD_L    = 0x00C0,
    IO_REG_DMA1DAD_H    = 0x00C2,
    IO_REG_DMA1CNT      = 0x00C4,
    IO_REG_DMA1CTL      = 0x00C6,

    IO_REG_DMA2SAD      = 0x00C8,
    IO_REG_DMA2SAD_L    = 0x00C8,
    IO_REG_DMA2SAD_H    = 0x00CA,
    IO_REG_DMA2DAD      = 0x00CC,
    IO_REG_DMA2DAD_L    = 0x00CC,
    IO_REG_DMA2DAD_H    = 0x00CE,
    IO_REG_DMA2CNT      = 0x00D0,
    IO_REG_DMA2CTL      = 0x00D2,

    IO_REG_DMA3SAD      = 0x00D4,
    IO_REG_DMA3SAD_L    = 0x00D4,
    IO_REG_DMA3SAD_H    = 0x00D6,
    IO_REG_DMA3DAD      = 0x00D8,
    IO_REG_DMA3DAD_L    = 0x00D8,
    IO_REG_DMA3DAD_H    = 0x00DA,
    IO_REG_DMA3CNT      = 0x00DC,
    IO_REG_DMA3CTL      = 0x00DE,

    /* Timer */
    IO_REG_TM0CNT       = 0x0100,
    IO_REG_TM0CNT_L     = 0x0100,
    IO_REG_TM0CNT_H     = 0x0102,
    IO_REG_TM1CNT       = 0x0104,
    IO_REG_TM1CNT_L     = 0x0104,
    IO_REG_TM1CNT_H     = 0x0106,
    IO_REG_TM2CNT       = 0x0108,
    IO_REG_TM2CNT_L     = 0x0108,
    IO_REG_TM2CNT_H     = 0x010A,
    IO_REG_TM3CNT       = 0x010C,
    IO_REG_TM3CNT_L     = 0x010C,
    IO_REG_TM3CNT_H     = 0x010E,

    /* Input */
    IO_REG_KEYINPUT     = 0x0130,
    IO_REG_KEYCNT       = 0x0132,

    /* Serial Communication (2) */
    IO_REG_SIOCNT       = 0x0128,
    IO_REG_RCNT         = 0x0134,
    IO_REG_IR           = 0x0136,
    IO_REG_UNKNOWN_1    = 0x0142,
    IO_REG_UNKNOWN_2    = 0x015A,

    /* Interrupts */

    IO_REG_IE           = 0x0200,
    IO_REG_IF           = 0x0202,
    IO_REG_WAITCNT      = 0x0204,
    IO_REG_IME          = 0x0208,

    /* System */

    IO_REG_POSTFLG      = 0x0300,
    IO_REG_HALTCNT      = 0x0301,
    IO_REG_UNKNOWN_3    = 0x0302,

    IO_REG_END,
};

#define GBA_MATRIX_MAPPINGS_MAX 16

// A background tile map entry, and one line of a tile's pixels.
typedef struct TileEntry {
    uint16_t tileNum;
    bool hFlip;
    bool vFlip;
    uint8_t palette;
} TileEntry;

struct TileLine {
    uint32_t pixels[8];
};

typedef struct GBAMatrix {
    uint32_t cmd;
    uint32_t paddr;
    uint32_t vaddr;
    uint32_t size;

    uint32_t mappings[GBA_MATRIX_MAPPINGS_MAX];
} GBAMatrix_t;

// One Game Boy Advance: the whole console's state and the code that runs
// it. Objects are independent of each other and of the frontend thread, so
// each can run in a thread of its own; the frontend services one through
// its EmulatorHost.
class GBA final : public Emulator {
public:
    explicit GBA(EmulatorHost* host = nullptr);
    ~GBA() override;

    void emuMain(int ticks) override;
    void emuReset() override;
    void emuCleanUp() override;
#ifdef __LIBRETRO__
    bool emuReadState(const uint8_t* data) override;
    unsigned emuWriteState(uint8_t* data) override;
#else
    bool emuReadBattery(const char* file) override;
    bool emuWriteBattery(const char* file) override;
    bool emuReadState(const char* file) override;
    bool emuWriteState(const char* file) override;
    bool emuReadMemState(char* data, int size) override;
    bool emuWriteMemState(char* data, int available, long& reserved) override;
    bool emuSnapshot(std::vector<uint8_t>& out) override;
    bool emuRestore(const std::vector<uint8_t>& snapshot) override;
    bool emuWritePNG(const char* file) override;
    bool emuWriteBMP(const char* file) override;
#endif
    void emuUpdateCPSR() override;

    // The cartridge clock's serial state (gbaRtc.cpp).
    enum RTCSTATE {
        IDLE = 0,
        COMMAND,
        DATA,
        READDATA
    };

    typedef struct
    {
        uint8_t byte0;
        uint8_t select;
        uint8_t enable;
        uint8_t command;
        int dataLen;
        int bits;
        RTCSTATE state;
        uint8_t data[12];
        // reserved variables for future
        uint8_t reserved[12];
        bool reserved2;
        uint32_t reserved3;
    } RTCCLOCKDATA;

    // The events pending on this console (DMA, IRQ and video timing).
    GbaScheduler gbaScheduler;

    // ---- member functions
    void arm000(uint32_t opcode);
    void arm001(uint32_t opcode);
    void arm002(uint32_t opcode);
    void arm003(uint32_t opcode);
    void arm004(uint32_t opcode);
    void arm005(uint32_t opcode);
    void arm006(uint32_t opcode);
    void arm007(uint32_t opcode);
    void arm010(uint32_t opcode);
    void arm011(uint32_t opcode);
    void arm012(uint32_t opcode);
    void arm013(uint32_t opcode);
    void arm014(uint32_t opcode);
    void arm015(uint32_t opcode);
    void arm016(uint32_t opcode);
    void arm017(uint32_t opcode);
    void arm020(uint32_t opcode);
    void arm021(uint32_t opcode);
    void arm022(uint32_t opcode);
    void arm023(uint32_t opcode);
    void arm024(uint32_t opcode);
    void arm025(uint32_t opcode);
    void arm026(uint32_t opcode);
    void arm027(uint32_t opcode);
    void arm030(uint32_t opcode);
    void arm031(uint32_t opcode);
    void arm032(uint32_t opcode);
    void arm033(uint32_t opcode);
    void arm034(uint32_t opcode);
    void arm035(uint32_t opcode);
    void arm036(uint32_t opcode);
    void arm037(uint32_t opcode);
    void arm040(uint32_t opcode);
    void arm041(uint32_t opcode);
    void arm042(uint32_t opcode);
    void arm043(uint32_t opcode);
    void arm044(uint32_t opcode);
    void arm045(uint32_t opcode);
    void arm046(uint32_t opcode);
    void arm047(uint32_t opcode);
    void arm050(uint32_t opcode);
    void arm051(uint32_t opcode);
    void arm052(uint32_t opcode);
    void arm053(uint32_t opcode);
    void arm054(uint32_t opcode);
    void arm055(uint32_t opcode);
    void arm056(uint32_t opcode);
    void arm057(uint32_t opcode);
    void arm060(uint32_t opcode);
    void arm061(uint32_t opcode);
    void arm062(uint32_t opcode);
    void arm063(uint32_t opcode);
    void arm064(uint32_t opcode);
    void arm065(uint32_t opcode);
    void arm066(uint32_t opcode);
    void arm067(uint32_t opcode);
    void arm070(uint32_t opcode);
    void arm071(uint32_t opcode);
    void arm072(uint32_t opcode);
    void arm073(uint32_t opcode);
    void arm074(uint32_t opcode);
    void arm075(uint32_t opcode);
    void arm076(uint32_t opcode);
    void arm077(uint32_t opcode);
    void arm080(uint32_t opcode);
    void arm081(uint32_t opcode);
    void arm082(uint32_t opcode);
    void arm083(uint32_t opcode);
    void arm084(uint32_t opcode);
    void arm085(uint32_t opcode);
    void arm086(uint32_t opcode);
    void arm087(uint32_t opcode);
    void arm090(uint32_t opcode);
    void arm091(uint32_t opcode);
    void arm092(uint32_t opcode);
    void arm093(uint32_t opcode);
    void arm094(uint32_t opcode);
    void arm095(uint32_t opcode);
    void arm096(uint32_t opcode);
    void arm097(uint32_t opcode);
    void arm0A0(uint32_t opcode);
    void arm0A1(uint32_t opcode);
    void arm0A2(uint32_t opcode);
    void arm0A3(uint32_t opcode);
    void arm0A4(uint32_t opcode);
    void arm0A5(uint32_t opcode);
    void arm0A6(uint32_t opcode);
    void arm0A7(uint32_t opcode);
    void arm0B0(uint32_t opcode);
    void arm0B1(uint32_t opcode);
    void arm0B2(uint32_t opcode);
    void arm0B3(uint32_t opcode);
    void arm0B4(uint32_t opcode);
    void arm0B5(uint32_t opcode);
    void arm0B6(uint32_t opcode);
    void arm0B7(uint32_t opcode);
    void arm0C0(uint32_t opcode);
    void arm0C1(uint32_t opcode);
    void arm0C2(uint32_t opcode);
    void arm0C3(uint32_t opcode);
    void arm0C4(uint32_t opcode);
    void arm0C5(uint32_t opcode);
    void arm0C6(uint32_t opcode);
    void arm0C7(uint32_t opcode);
    void arm0D0(uint32_t opcode);
    void arm0D1(uint32_t opcode);
    void arm0D2(uint32_t opcode);
    void arm0D3(uint32_t opcode);
    void arm0D4(uint32_t opcode);
    void arm0D5(uint32_t opcode);
    void arm0D6(uint32_t opcode);
    void arm0D7(uint32_t opcode);
    void arm0E0(uint32_t opcode);
    void arm0E1(uint32_t opcode);
    void arm0E2(uint32_t opcode);
    void arm0E3(uint32_t opcode);
    void arm0E4(uint32_t opcode);
    void arm0E5(uint32_t opcode);
    void arm0E6(uint32_t opcode);
    void arm0E7(uint32_t opcode);
    void arm0F0(uint32_t opcode);
    void arm0F1(uint32_t opcode);
    void arm0F2(uint32_t opcode);
    void arm0F3(uint32_t opcode);
    void arm0F4(uint32_t opcode);
    void arm0F5(uint32_t opcode);
    void arm0F6(uint32_t opcode);
    void arm0F7(uint32_t opcode);
    void arm110(uint32_t opcode);
    void arm111(uint32_t opcode);
    void arm112(uint32_t opcode);
    void arm113(uint32_t opcode);
    void arm114(uint32_t opcode);
    void arm115(uint32_t opcode);
    void arm116(uint32_t opcode);
    void arm117(uint32_t opcode);
    void arm130(uint32_t opcode);
    void arm131(uint32_t opcode);
    void arm132(uint32_t opcode);
    void arm133(uint32_t opcode);
    void arm134(uint32_t opcode);
    void arm135(uint32_t opcode);
    void arm136(uint32_t opcode);
    void arm137(uint32_t opcode);
    void arm150(uint32_t opcode);
    void arm151(uint32_t opcode);
    void arm152(uint32_t opcode);
    void arm153(uint32_t opcode);
    void arm154(uint32_t opcode);
    void arm155(uint32_t opcode);
    void arm156(uint32_t opcode);
    void arm157(uint32_t opcode);
    void arm170(uint32_t opcode);
    void arm171(uint32_t opcode);
    void arm172(uint32_t opcode);
    void arm173(uint32_t opcode);
    void arm174(uint32_t opcode);
    void arm175(uint32_t opcode);
    void arm176(uint32_t opcode);
    void arm177(uint32_t opcode);
    void arm180(uint32_t opcode);
    void arm181(uint32_t opcode);
    void arm182(uint32_t opcode);
    void arm183(uint32_t opcode);
    void arm184(uint32_t opcode);
    void arm185(uint32_t opcode);
    void arm186(uint32_t opcode);
    void arm187(uint32_t opcode);
    void arm190(uint32_t opcode);
    void arm191(uint32_t opcode);
    void arm192(uint32_t opcode);
    void arm193(uint32_t opcode);
    void arm194(uint32_t opcode);
    void arm195(uint32_t opcode);
    void arm196(uint32_t opcode);
    void arm197(uint32_t opcode);
    void arm1A0(uint32_t opcode);
    void arm1A1(uint32_t opcode);
    void arm1A2(uint32_t opcode);
    void arm1A3(uint32_t opcode);
    void arm1A4(uint32_t opcode);
    void arm1A5(uint32_t opcode);
    void arm1A6(uint32_t opcode);
    void arm1A7(uint32_t opcode);
    void arm1B0(uint32_t opcode);
    void arm1B1(uint32_t opcode);
    void arm1B2(uint32_t opcode);
    void arm1B3(uint32_t opcode);
    void arm1B4(uint32_t opcode);
    void arm1B5(uint32_t opcode);
    void arm1B6(uint32_t opcode);
    void arm1B7(uint32_t opcode);
    void arm1C0(uint32_t opcode);
    void arm1C1(uint32_t opcode);
    void arm1C2(uint32_t opcode);
    void arm1C3(uint32_t opcode);
    void arm1C4(uint32_t opcode);
    void arm1C5(uint32_t opcode);
    void arm1C6(uint32_t opcode);
    void arm1C7(uint32_t opcode);
    void arm1D0(uint32_t opcode);
    void arm1D1(uint32_t opcode);
    void arm1D2(uint32_t opcode);
    void arm1D3(uint32_t opcode);
    void arm1D4(uint32_t opcode);
    void arm1D5(uint32_t opcode);
    void arm1D6(uint32_t opcode);
    void arm1D7(uint32_t opcode);
    void arm1E0(uint32_t opcode);
    void arm1E1(uint32_t opcode);
    void arm1E2(uint32_t opcode);
    void arm1E3(uint32_t opcode);
    void arm1E4(uint32_t opcode);
    void arm1E5(uint32_t opcode);
    void arm1E6(uint32_t opcode);
    void arm1E7(uint32_t opcode);
    void arm1F0(uint32_t opcode);
    void arm1F1(uint32_t opcode);
    void arm1F2(uint32_t opcode);
    void arm1F3(uint32_t opcode);
    void arm1F4(uint32_t opcode);
    void arm1F5(uint32_t opcode);
    void arm1F6(uint32_t opcode);
    void arm1F7(uint32_t opcode);
    void arm200(uint32_t opcode);
    void arm210(uint32_t opcode);
    void arm220(uint32_t opcode);
    void arm230(uint32_t opcode);
    void arm240(uint32_t opcode);
    void arm250(uint32_t opcode);
    void arm260(uint32_t opcode);
    void arm270(uint32_t opcode);
    void arm280(uint32_t opcode);
    void arm290(uint32_t opcode);
    void arm2A0(uint32_t opcode);
    void arm2B0(uint32_t opcode);
    void arm2C0(uint32_t opcode);
    void arm2D0(uint32_t opcode);
    void arm2E0(uint32_t opcode);
    void arm2F0(uint32_t opcode);
    void arm310(uint32_t opcode);
    void arm330(uint32_t opcode);
    void arm350(uint32_t opcode);
    void arm370(uint32_t opcode);
    void arm380(uint32_t opcode);
    void arm390(uint32_t opcode);
    void arm3A0(uint32_t opcode);
    void arm3B0(uint32_t opcode);
    void arm3C0(uint32_t opcode);
    void arm3D0(uint32_t opcode);
    void arm3E0(uint32_t opcode);
    void arm3F0(uint32_t opcode);
    void thumb00_00(uint32_t opcode);
    void thumb00_01(uint32_t opcode);
    void thumb00_02(uint32_t opcode);
    void thumb00_03(uint32_t opcode);
    void thumb00_04(uint32_t opcode);
    void thumb00_05(uint32_t opcode);
    void thumb00_06(uint32_t opcode);
    void thumb00_07(uint32_t opcode);
    void thumb00_08(uint32_t opcode);
    void thumb00_09(uint32_t opcode);
    void thumb00_0A(uint32_t opcode);
    void thumb00_0B(uint32_t opcode);
    void thumb00_0C(uint32_t opcode);
    void thumb00_0D(uint32_t opcode);
    void thumb00_0E(uint32_t opcode);
    void thumb00_0F(uint32_t opcode);
    void thumb00_10(uint32_t opcode);
    void thumb00_11(uint32_t opcode);
    void thumb00_12(uint32_t opcode);
    void thumb00_13(uint32_t opcode);
    void thumb00_14(uint32_t opcode);
    void thumb00_15(uint32_t opcode);
    void thumb00_16(uint32_t opcode);
    void thumb00_17(uint32_t opcode);
    void thumb00_18(uint32_t opcode);
    void thumb00_19(uint32_t opcode);
    void thumb00_1A(uint32_t opcode);
    void thumb00_1B(uint32_t opcode);
    void thumb00_1C(uint32_t opcode);
    void thumb00_1D(uint32_t opcode);
    void thumb00_1E(uint32_t opcode);
    void thumb00_1F(uint32_t opcode);
    void thumb08_00(uint32_t opcode);
    void thumb08_01(uint32_t opcode);
    void thumb08_02(uint32_t opcode);
    void thumb08_03(uint32_t opcode);
    void thumb08_04(uint32_t opcode);
    void thumb08_05(uint32_t opcode);
    void thumb08_06(uint32_t opcode);
    void thumb08_07(uint32_t opcode);
    void thumb08_08(uint32_t opcode);
    void thumb08_09(uint32_t opcode);
    void thumb08_0A(uint32_t opcode);
    void thumb08_0B(uint32_t opcode);
    void thumb08_0C(uint32_t opcode);
    void thumb08_0D(uint32_t opcode);
    void thumb08_0E(uint32_t opcode);
    void thumb08_0F(uint32_t opcode);
    void thumb08_10(uint32_t opcode);
    void thumb08_11(uint32_t opcode);
    void thumb08_12(uint32_t opcode);
    void thumb08_13(uint32_t opcode);
    void thumb08_14(uint32_t opcode);
    void thumb08_15(uint32_t opcode);
    void thumb08_16(uint32_t opcode);
    void thumb08_17(uint32_t opcode);
    void thumb08_18(uint32_t opcode);
    void thumb08_19(uint32_t opcode);
    void thumb08_1A(uint32_t opcode);
    void thumb08_1B(uint32_t opcode);
    void thumb08_1C(uint32_t opcode);
    void thumb08_1D(uint32_t opcode);
    void thumb08_1E(uint32_t opcode);
    void thumb08_1F(uint32_t opcode);
    void thumb10_00(uint32_t opcode);
    void thumb10_01(uint32_t opcode);
    void thumb10_02(uint32_t opcode);
    void thumb10_03(uint32_t opcode);
    void thumb10_04(uint32_t opcode);
    void thumb10_05(uint32_t opcode);
    void thumb10_06(uint32_t opcode);
    void thumb10_07(uint32_t opcode);
    void thumb10_08(uint32_t opcode);
    void thumb10_09(uint32_t opcode);
    void thumb10_0A(uint32_t opcode);
    void thumb10_0B(uint32_t opcode);
    void thumb10_0C(uint32_t opcode);
    void thumb10_0D(uint32_t opcode);
    void thumb10_0E(uint32_t opcode);
    void thumb10_0F(uint32_t opcode);
    void thumb10_10(uint32_t opcode);
    void thumb10_11(uint32_t opcode);
    void thumb10_12(uint32_t opcode);
    void thumb10_13(uint32_t opcode);
    void thumb10_14(uint32_t opcode);
    void thumb10_15(uint32_t opcode);
    void thumb10_16(uint32_t opcode);
    void thumb10_17(uint32_t opcode);
    void thumb10_18(uint32_t opcode);
    void thumb10_19(uint32_t opcode);
    void thumb10_1A(uint32_t opcode);
    void thumb10_1B(uint32_t opcode);
    void thumb10_1C(uint32_t opcode);
    void thumb10_1D(uint32_t opcode);
    void thumb10_1E(uint32_t opcode);
    void thumb10_1F(uint32_t opcode);
    void thumb18_0(uint32_t opcode);
    void thumb18_1(uint32_t opcode);
    void thumb18_2(uint32_t opcode);
    void thumb18_3(uint32_t opcode);
    void thumb18_4(uint32_t opcode);
    void thumb18_5(uint32_t opcode);
    void thumb18_6(uint32_t opcode);
    void thumb18_7(uint32_t opcode);
    void thumb1A_0(uint32_t opcode);
    void thumb1A_1(uint32_t opcode);
    void thumb1A_2(uint32_t opcode);
    void thumb1A_3(uint32_t opcode);
    void thumb1A_4(uint32_t opcode);
    void thumb1A_5(uint32_t opcode);
    void thumb1A_6(uint32_t opcode);
    void thumb1A_7(uint32_t opcode);
    void thumb1C_0(uint32_t opcode);
    void thumb1C_1(uint32_t opcode);
    void thumb1C_2(uint32_t opcode);
    void thumb1C_3(uint32_t opcode);
    void thumb1C_4(uint32_t opcode);
    void thumb1C_5(uint32_t opcode);
    void thumb1C_6(uint32_t opcode);
    void thumb1C_7(uint32_t opcode);
    void thumb1E_0(uint32_t opcode);
    void thumb1E_1(uint32_t opcode);
    void thumb1E_2(uint32_t opcode);
    void thumb1E_3(uint32_t opcode);
    void thumb1E_4(uint32_t opcode);
    void thumb1E_5(uint32_t opcode);
    void thumb1E_6(uint32_t opcode);
    void thumb1E_7(uint32_t opcode);
    void BIOS_ArcTan();
    void BIOS_ArcTan2();
    void BIOS_BgAffineSet();
    void BIOS_BitUnPack();
    void BIOS_CpuFastSet();
    void BIOS_CpuSet();
    void BIOS_Diff16bitUnFilter();
    void BIOS_Diff8bitUnFilterVram();
    void BIOS_Diff8bitUnFilterWram();
    void BIOS_Div();
    void BIOS_DivARM();
    void BIOS_EReader_ScanCard(int swi_num);
    void BIOS_GetBiosChecksum();
    void BIOS_HuffUnComp();
    void BIOS_LZ77UnCompVram();
    void BIOS_LZ77UnCompWram();
    void BIOS_MidiKey2Freq();
    void BIOS_ObjAffineSet();
    void BIOS_RLUnCompVram();
    void BIOS_RLUnCompWram();
    void BIOS_RegisterRamReset(uint32_t flags);
    void BIOS_RegisterRamReset();
    void BIOS_SndDriverInit();
    void BIOS_SndDriverJmpTableCopy();
    void BIOS_SndDriverMix();
    void BIOS_SndDriverMode();
    void BIOS_SndDriverSub1(uint32_t p1);
    void BIOS_SndDriverVSync();
    void BIOS_SndDriverVSyncOff();
    void BIOS_SndDriverVSyncOn();
    int32_t BIOS_SndDriver_3e4(uint32_t const r0a, uint32_t const r1a);
    void BIOS_SndDriver_b4c(uint32_t r0, uint32_t r1, uint32_t r2);
    bool BIOS_SndDriver_ba4(uint32_t r0, uint32_t r4r12);
    void BIOS_SoftReset();
    void BIOS_Sqrt();
    void CPUApplyTimingState(const std::vector<uint8_t>& in);
    void CPUCheckDMA(int reason, int dmamask);
    void CPUCleanUp();
    void CPUCompareVCOUNT();
    bool CPUExportEepromFile(const char* fileName);
    bool CPUImportEepromFile(const char* fileName);
    void CPUInit(const char* biosFileName, bool useBiosFile);
    void CPUInterrupt();
    bool CPUIsELF(const char* file);
    static bool CPUIsGBABios(const char* file);
    bool CPUIsGBAImage(const char* file);
    bool CPUIsZipFile(const char* file);
    int CPULoadRom(const char* szFile);
    int CPULoadRomData(const char* data, int size);
    // A GBA with no cartridge in it, which waits for another machine to send
    // it a program. Returns 0 if there is no memory.
    int CPULoadNoCartridge();
    bool HasNoCartridge() const { return no_cartridge; }
    void CPULoop(int ticks);
    // Raise the serial interrupt (IF bit 7) on behalf of the link layer.
    // Sets IF and re-arms the kSchedIrq scheduler event; gbaLink.cpp must
    // use this instead of writing IF directly, or a game halted in
    // IntrWait on the serial IRQ is never woken.
    void CPURaiseSioIRQ();
    // Normal mode transfers on the link cable (internal/linkNormal.h), of 8 or
    // 32 bits: the word that this side sends, and one that came from another
    // side with its clock, if the game waits for that.
    uint32_t CPUNormalWord(bool is_32_bits) const;
    void CPUTakeNormalWord(uint32_t word, bool is_32_bits);
    uint8_t CPUReadBackup(uint32_t address);
    bool CPUReadBatteryFile(const char* fileName);
    uint8_t CPUReadByte(uint32_t address);
    bool CPUReadGSASPSnapshot(const char* fileName);
    bool CPUReadGSASnapshot(const char* fileName);
    uint32_t CPUReadHalfWord(uint32_t address);
    int32_t CPUReadHalfWordSigned(uint32_t address);
    bool CPUReadMemState(char* memory, int available);
    uint32_t CPUReadMemory(uint32_t address);
    uint32_t CPUReadOpenBus();
    bool CPUReadState(const uint8_t* data);
    bool CPUReadState(gzFile gzFile);
    bool CPUReadState(const char* file);
    void CPUReset();
    // Schedule the kSchedSio completion event `cycles` from now: it clears
    // the SIOCNT busy bit and raises the serial IRQ if enabled. Used by the
    // link layer for transfers that must complete after a realistic delay
    // (an IRQ raised synchronously races the game's IntrWait entry).
    void CPUScheduleSioCompletion(int cycles);
    void CPUSoftwareInterrupt();
    void BIOS_EnterCall();
    void CPUSoftwareInterrupt(int comment);
    void CPUSwap(volatile uint32_t* a, volatile uint32_t* b);
    void CPUSwap(uint32_t* a, uint32_t* b);
    // Per-cycle bus-state simulator helpers (scaffolding for a future
    // halfword-FIFO prefetch model). See project_dma_cycle_rework.md for the
    // roadmap and the hill-climbing iteration log demonstrating why the
    // rewrite cannot complete in a single session.
    void CPUSwitchMode(int mode, bool saveState, bool breakLoop);
    // Per-cycle bus-state simulator helpers (scaffolding for a future
    // halfword-FIFO prefetch model). See project_dma_cycle_rework.md for the
    // roadmap and the hill-climbing iteration log demonstrating why the
    // rewrite cannot complete in a single session.
    void CPUSwitchMode(int mode, bool saveState);
    void CPUTestIRQ(bool software_unmask = false, int delay_bias = 0,
                              bool matured_return = false);
    std::vector<uint8_t> CPUTimingState();
    size_t CPUTimingStateSize();
    void CPUUndefinedException();
    void CPUUpdateCPSR();
    void CPUUpdateFlags(bool breakLoop);
    void CPUUpdateFlags();
    void CPUUpdateRegister(uint32_t address, uint16_t value);
    void CPUUpdateRender();
    void CPUUpdateRenderBuffers(bool force);
    int CPUUpdateTicks();
    void CPUUpdateWindow0();
    void CPUUpdateWindow1();
    bool CPUWriteBMPFile(const char* fileName);
    void CPUWriteBackup(uint32_t address, uint8_t value);
    bool CPUWriteBatteryFile(const char* fileName);
    void CPUWriteByte(uint32_t address, uint8_t b);
    bool CPUWriteGSASnapshot(const char* fileName,
    const char* title,
    const char* desc,
    const char* notes);
    void CPUWriteHalfWord(uint32_t address, uint16_t value);
    bool CPUWriteMemState(char* memory, int available, long& reserved);
    void CPUWriteMemory(uint32_t address, uint32_t value);
    bool CPUWritePNGFile(const char* fileName);
    unsigned int CPUWriteState(uint8_t* data);
    bool CPUWriteState(gzFile gzFile);
    bool CPUWriteState(const char* file);
    int CheckEReaderRegion(void);
    int16_t Downcast16(int32_t value);
    uint16_t DowncastU16(uint32_t value);
    void EReaderWriteMemory(uint32_t address, uint32_t value);
    void GBAEmulate(int ticks);
    // One frame, without the link modes that run frames themselves.
    void GBAEmulateFrame(int ticks);
    void GBAMatrixReset(GBAMatrix_t *matrix);
    void GBAMatrixWrite(GBAMatrix_t *matrix, uint32_t address, uint32_t value);
    void GBAMatrixWrite16(GBAMatrix_t *matrix, uint32_t address, uint16_t value);
    const char* GetLoadDotCodeFile();
    const char* GetSaveDotCodeFile();
    bool IsEEPROM(uint32_t address);
    bool IsGPIO(uint32_t address);
    bool mgbaLogIsRange(uint32_t address);
    const char* mgbaLogLevelName(uint16_t level);
    int LoadDotCodeData(int size, uint32_t* DCdata, unsigned long MEM1, unsigned long MEM2, int loadraw);
    void mgbaLogPublish(uint16_t flags);
    uint16_t ROMReadOOB(uint32_t address);
    // Read the debug-enable register. Returns true when `address` is the enable
    // register and writes the current value (0x1DEA if enabled, 0 otherwise)
    // into `out`.
    bool mgbaLogRead16(uint32_t address, uint16_t* out);
    // Reset state — called from CPUReset so the enable latch and buffer do
    // not persist across emulator reset.
    void mgbaLogReset();
    void ResetLoadDotCodeFile();
    void ResetSaveDotCodeFile();
    void SetGBATime();
    void SetLoadDotCodeFile(const char* szFile);
    void SetMapMasks();
    void SetSaveDotCodeFile(const char* szFile);
    void SetSaveType(int st);
    uint16_t SioStandaloneRcntWrite(uint16_t value, int multi_id);
    // Stand-alone (no link cable attached) SIO register write semantics,
    // shared between the link build (gbaLink.cpp falls back here when no link
    // driver is active) and the NO_LINK (libretro) build so both expose the
    // same CPU-visible serial-register behavior.
    void SioStandaloneSiocntWrite(uint16_t siocnt);
    bool mgbaLogWrite16(uint32_t address, uint16_t value);
    bool mgbaLogWrite32(uint32_t address, uint32_t value);
    // Write handlers (byte/halfword/word). Return true if the access was
    // consumed by this module — when false, the caller should fall back to its
    // default (usually "unwritable").
    bool mgbaLogWrite8(uint32_t address, uint8_t value);
    void _remapMatrix(GBAMatrix_t *matrix);
    void agbPrintEnable(bool enable);
    void agbPrintFlush();
    bool agbPrintIsEnabled();
    void agbPrintReset();
    bool agbPrintWrite(uint32_t address, uint16_t value);
    void applyTimer();
    void applyVerticalMosaic_FloorDiv(uint16_t control, int& realX, int& realY, int dmx, int dmy, int startX, int startY);
    void applyVerticalMosaic_Mod(uint16_t control, int& realX, int& realY, int dmx, int dmy);
    void arm009(uint32_t opcode);
    void arm00B(uint32_t opcode);
    void arm019(uint32_t opcode);
    void arm01B(uint32_t opcode);
    void arm01D(uint32_t opcode);
    void arm01F(uint32_t opcode);
    void arm029(uint32_t opcode);
    void arm039(uint32_t opcode);
    void arm04B(uint32_t opcode);
    void arm05B(uint32_t opcode);
    void arm05D(uint32_t opcode);
    void arm05F(uint32_t opcode);
    void arm089(uint32_t opcode);
    void arm08B(uint32_t opcode);
    void arm099(uint32_t opcode);
    void arm09B(uint32_t opcode);
    void arm09D(uint32_t opcode);
    void arm09F(uint32_t opcode);
    void arm0A9(uint32_t opcode);
    void arm0B9(uint32_t opcode);
    void arm0C9(uint32_t opcode);
    void arm0CB(uint32_t opcode);
    void arm0D9(uint32_t opcode);
    void arm0DB(uint32_t opcode);
    void arm0DD(uint32_t opcode);
    void arm0DF(uint32_t opcode);
    void arm0E9(uint32_t opcode);
    void arm0F9(uint32_t opcode);
    void arm100(uint32_t opcode);
    void arm109(uint32_t opcode);
    void arm10B(uint32_t opcode);
    void arm11B(uint32_t opcode);
    void arm11D(uint32_t opcode);
    void arm11F(uint32_t opcode);
    void arm120(uint32_t opcode);
    void arm121(uint32_t opcode);
    void arm12B(uint32_t opcode);
    void arm13B(uint32_t opcode);
    void arm13D(uint32_t opcode);
    void arm13F(uint32_t opcode);
    void arm140(uint32_t opcode);
    void arm149(uint32_t opcode);
    void arm14B(uint32_t opcode);
    void arm15B(uint32_t opcode);
    void arm15D(uint32_t opcode);
    void arm15F(uint32_t opcode);
    void arm160(uint32_t opcode);
    void arm16B(uint32_t opcode);
    void arm17B(uint32_t opcode);
    void arm17D(uint32_t opcode);
    void arm17F(uint32_t opcode);
    void arm18B(uint32_t opcode);
    void arm19B(uint32_t opcode);
    void arm19D(uint32_t opcode);
    void arm19F(uint32_t opcode);
    void arm1AB(uint32_t opcode);
    void arm1BB(uint32_t opcode);
    void arm1BD(uint32_t opcode);
    void arm1BF(uint32_t opcode);
    void arm1CB(uint32_t opcode);
    void arm1DB(uint32_t opcode);
    void arm1DD(uint32_t opcode);
    void arm1DF(uint32_t opcode);
    void arm1EB(uint32_t opcode);
    void arm1FB(uint32_t opcode);
    void arm1FD(uint32_t opcode);
    void arm1FF(uint32_t opcode);
    void arm320(uint32_t opcode);
    void arm360(uint32_t opcode);
    void arm400(uint32_t opcode);
    void arm410(uint32_t opcode);
    void arm440(uint32_t opcode);
    void arm450(uint32_t opcode);
    void arm480(uint32_t opcode);
    void arm490(uint32_t opcode);
    void arm4C0(uint32_t opcode);
    void arm4D0(uint32_t opcode);
    void arm500(uint32_t opcode);
    void arm510(uint32_t opcode);
    void arm520(uint32_t opcode);
    void arm530(uint32_t opcode);
    void arm540(uint32_t opcode);
    void arm550(uint32_t opcode);
    void arm560(uint32_t opcode);
    void arm570(uint32_t opcode);
    void arm580(uint32_t opcode);
    void arm590(uint32_t opcode);
    void arm5A0(uint32_t opcode);
    void arm5B0(uint32_t opcode);
    void arm5C0(uint32_t opcode);
    void arm5D0(uint32_t opcode);
    void arm5E0(uint32_t opcode);
    void arm5F0(uint32_t opcode);
    void arm600(uint32_t opcode);
    void arm602(uint32_t opcode);
    void arm604(uint32_t opcode);
    void arm606(uint32_t opcode);
    void arm610(uint32_t opcode);
    void arm612(uint32_t opcode);
    void arm614(uint32_t opcode);
    void arm616(uint32_t opcode);
    void arm640(uint32_t opcode);
    void arm642(uint32_t opcode);
    void arm644(uint32_t opcode);
    void arm646(uint32_t opcode);
    void arm650(uint32_t opcode);
    void arm652(uint32_t opcode);
    void arm654(uint32_t opcode);
    void arm656(uint32_t opcode);
    void arm680(uint32_t opcode);
    void arm682(uint32_t opcode);
    void arm684(uint32_t opcode);
    void arm686(uint32_t opcode);
    void arm690(uint32_t opcode);
    void arm692(uint32_t opcode);
    void arm694(uint32_t opcode);
    void arm696(uint32_t opcode);
    void arm6C0(uint32_t opcode);
    void arm6C2(uint32_t opcode);
    void arm6C4(uint32_t opcode);
    void arm6C6(uint32_t opcode);
    void arm6D0(uint32_t opcode);
    void arm6D2(uint32_t opcode);
    void arm6D4(uint32_t opcode);
    void arm6D6(uint32_t opcode);
    void arm700(uint32_t opcode);
    void arm702(uint32_t opcode);
    void arm704(uint32_t opcode);
    void arm706(uint32_t opcode);
    void arm710(uint32_t opcode);
    void arm712(uint32_t opcode);
    void arm714(uint32_t opcode);
    void arm716(uint32_t opcode);
    void arm720(uint32_t opcode);
    void arm722(uint32_t opcode);
    void arm724(uint32_t opcode);
    void arm726(uint32_t opcode);
    void arm730(uint32_t opcode);
    void arm732(uint32_t opcode);
    void arm734(uint32_t opcode);
    void arm736(uint32_t opcode);
    void arm740(uint32_t opcode);
    void arm742(uint32_t opcode);
    void arm744(uint32_t opcode);
    void arm746(uint32_t opcode);
    void arm750(uint32_t opcode);
    void arm752(uint32_t opcode);
    void arm754(uint32_t opcode);
    void arm756(uint32_t opcode);
    void arm760(uint32_t opcode);
    void arm762(uint32_t opcode);
    void arm764(uint32_t opcode);
    void arm766(uint32_t opcode);
    void arm770(uint32_t opcode);
    void arm772(uint32_t opcode);
    void arm774(uint32_t opcode);
    void arm776(uint32_t opcode);
    void arm780(uint32_t opcode);
    void arm782(uint32_t opcode);
    void arm784(uint32_t opcode);
    void arm786(uint32_t opcode);
    void arm790(uint32_t opcode);
    void arm792(uint32_t opcode);
    void arm794(uint32_t opcode);
    void arm796(uint32_t opcode);
    void arm7A0(uint32_t opcode);
    void arm7A2(uint32_t opcode);
    void arm7A4(uint32_t opcode);
    void arm7A6(uint32_t opcode);
    void arm7B0(uint32_t opcode);
    void arm7B2(uint32_t opcode);
    void arm7B4(uint32_t opcode);
    void arm7B6(uint32_t opcode);
    void arm7C0(uint32_t opcode);
    void arm7C2(uint32_t opcode);
    void arm7C4(uint32_t opcode);
    void arm7C6(uint32_t opcode);
    void arm7D0(uint32_t opcode);
    void arm7D2(uint32_t opcode);
    void arm7D4(uint32_t opcode);
    void arm7D6(uint32_t opcode);
    void arm7E0(uint32_t opcode);
    void arm7E2(uint32_t opcode);
    void arm7E4(uint32_t opcode);
    void arm7E6(uint32_t opcode);
    void arm7F0(uint32_t opcode);
    void arm7F2(uint32_t opcode);
    void arm7F4(uint32_t opcode);
    void arm7F6(uint32_t opcode);
    uint32_t arm7_mull_c_flag(uint32_t rm, uint32_t rs, bool sign_rs);
    int arm7_mull_m_cycles(uint32_t rs, bool sign_ext);
    void arm800(uint32_t opcode);
    void arm810(uint32_t opcode);
    void arm820(uint32_t opcode);
    void arm830(uint32_t opcode);
    void arm840(uint32_t opcode);
    void arm850(uint32_t opcode);
    void arm860(uint32_t opcode);
    void arm870(uint32_t opcode);
    void arm880(uint32_t opcode);
    void arm890(uint32_t opcode);
    void arm8A0(uint32_t opcode);
    void arm8B0(uint32_t opcode);
    void arm8C0(uint32_t opcode);
    void arm8D0(uint32_t opcode);
    void arm8E0(uint32_t opcode);
    void arm8F0(uint32_t opcode);
    void arm900(uint32_t opcode);
    void arm910(uint32_t opcode);
    void arm920(uint32_t opcode);
    void arm930(uint32_t opcode);
    void arm940(uint32_t opcode);
    void arm950(uint32_t opcode);
    void arm960(uint32_t opcode);
    void arm970(uint32_t opcode);
    void arm980(uint32_t opcode);
    void arm990(uint32_t opcode);
    void arm9A0(uint32_t opcode);
    void arm9B0(uint32_t opcode);
    void arm9C0(uint32_t opcode);
    void arm9D0(uint32_t opcode);
    void arm9E0(uint32_t opcode);
    void arm9F0(uint32_t opcode);
    void armA00(uint32_t opcode);
    void armB00(uint32_t opcode);
    void armBreakpoint(uint32_t opcode);
    void armE01(uint32_t opcode);
    void armE80(uint32_t opcode);
    int armExecute();
    void armF00(uint32_t opcode);
    void armUnknownInsn(VBAM_MAYBE_UNUSED uint32_t opcode);
    uint32_t blockXferSramLowBits(uint32_t address, uint32_t base);
    int busPrefetchAbortStall(uint32_t dataAddr, int elapsed);
    int busPrefetchRomFloor(int legacy, int pure, int halfwords, bool cartData);
    int busPrefetchRomStall();
    void chargeVramContention(unsigned origAddr, bool wide);
    void chatsCBAScramble(uint8_t* array, int count, uint8_t b);
    void cheatsAdd(const char* codeStr,
    const char* desc,
    uint32_t rawaddress,
    uint32_t address,
    uint32_t value,
    int code,
    int size);
    void cheatsAddCBACode(const char* code, const char* desc);
    void cheatsAddCheatCode(const char* code, const char* desc);
    void cheatsAddGSACode(const char* code, const char* desc, bool v3);
    void cheatsCBAArrayToValue(uint8_t* array, uint8_t* dest);
    uint16_t cheatsCBACalcCRC(uint8_t* rom, int count);
    uint32_t cheatsCBACalcIndex(uint32_t x, uint32_t y);
    void cheatsCBAChangeEncryption(uint32_t* seed);
    void cheatsCBADecrypt(uint8_t* decrypt);
    uint32_t cheatsCBAEncWorker();
    void cheatsCBAGenTable();
    uint16_t cheatsCBAGenValue(uint32_t x, uint32_t y, uint32_t z);
    int cheatsCBAGetCount();
    uint16_t cheatsCBAGetData(uint8_t* array);
    uint32_t cheatsCBAGetValue(uint8_t* array);
    void cheatsCBAParseSeedCode(uint32_t address, uint32_t value, uint32_t* array);
    void cheatsCBAReverseArray(uint8_t* array, uint8_t* dest);
    bool cheatsCBAShouldDecrypt();
    void cheatsCBAUpdateSeedBuffer(uint32_t address, uint8_t* buffer, int count);
    int cheatsCheckKeys(uint32_t keys, uint32_t extended);
    void cheatsDecryptGSACode(uint32_t& address, uint32_t& value, bool v3);
    void cheatsDelete(int number, bool restore);
    void cheatsDeleteAll(bool restore);
    void cheatsDisable(int i);
    void cheatsEnable(int i);
    void cheatsGSAChangeEncryption(uint16_t value, bool v3);
    uint16_t cheatsGSAGetDeadface(bool v3);
    uint8_t cheatsGetType(uint32_t address);
    bool cheatsImportGSACodeFile(const char* name, int game, bool v3);
    bool cheatsLoadCheatList(const char* file);
    void cheatsReadGame(gzFile file, int version);
    void cheatsReadGameSkip(gzFile file, int version);
    void cheatsSaveCheatList(const char* file);
    void cheatsSaveGame(gzFile file);
    bool cheatsVerifyCheatCode(const char* code, const char* desc);
    void cheatsWriteByte(uint32_t address, uint8_t value);
    void cheatsWriteHalfWord(uint32_t address, uint16_t value);
    void cheatsWriteMemory(uint32_t address, uint32_t value);
    int codeTicksAccess16(uint32_t address);
    int codeTicksAccess32(uint32_t address);
    int codeTicksAccessSeq16(uint32_t address);
    int codeTicksAccessSeq32(uint32_t address);
    unsigned computeBgFetchMask(uint16_t dispcnt);
    int computeVramContentionStall(int wait, int extra);
    void count(uint32_t opcode, int cond_res);
    void cpuEnableProfiling(int hz);
    void cpuMasterCodeCheck();
#ifdef PROFILING
    void cpuProfil(profile_segment* seg);
#endif
    int dataTicksAccess16(uint32_t address);
    int dataTicksAccess32(uint32_t address);
    int dataTicksAccessSeq16(uint32_t address);
    int dataTicksAccessSeq32(uint32_t address);
    void doDMA(int ch, uint32_t& s, uint32_t& d, uint32_t si, uint32_t di, uint32_t c, int transfer32, bool isFIFO);
    void doMirroring(bool b);
    void drawAffineLine240(int mode, uint16_t control,
    uint16_t x_l, uint16_t x_h,
    uint16_t y_l, uint16_t y_h,
    uint16_t pa, uint16_t pb, uint16_t pc, uint16_t pd,
    int& currentX, int& currentY, uint32_t* line);
    void eepromInit();
    int eepromRead(uint32_t);
    void eepromReadGame(const uint8_t*& data);
    void eepromReadGame(gzFile gzFile, int version);
    void eepromReadGameSkip(gzFile gzFile, int version);
    void eepromReset();
    void eepromSanitizeSaveState();
    // !defined(__LIBRETRO__)
    void eepromSaveGame(uint8_t*& data);
    // !defined(__LIBRETRO__)
    void eepromSaveGame(gzFile gzFile);
    void eepromSetSize(int size);
    void eepromWrite(uint32_t , uint8_t value);
    void flashDelayedWrite(uint32_t address, uint8_t b);
    // What the ROM's library strings say of its save chip and clock.
    struct SaveDetection {
        int save_type;  // GBA_SAVE_*
        int flash_size; // 0x10000 or 0x20000
        bool rtc;
    };
    // Reads them, and changes nothing: for a dialog over a running game.
    SaveDetection flashDetect(const int size) const;
    // Sets this console up by them, as a game is loaded.
    void flashDetectSaveType(const int size);
    void flashInit();
    uint8_t flashRead(uint32_t address);
    void flashReadGame(const uint8_t*& data);
    void flashReadGame(gzFile gzFile, int version);
    void flashReadGameSkip(gzFile gzFile, int version);
    void flashReset();
    void flashSanitizeSaveState();
    void flashSaveDecide(uint32_t address, uint8_t b);
    // !defined(__LIBRETRO__)
    void flashSaveGame(uint8_t*& data);
    // !defined(__LIBRETRO__)
    void flashSaveGame(gzFile gzFile);
    void flashSetSize(int size);
    void flashWrite(uint32_t address, uint8_t b);
    // Retrieve the current ROM size in bytes.
    // NOTE: size will not be always be power-of-twos, dont use for mask calculation
    size_t gbaGetRomSize();
    void gbaScheduler_OnSioComplete();
    int gbaTimerEnablePhase(int n);
    uint16_t gbaTimerLiveRead(int n);
    uint16_t gbaTimerLiveValue(int n, int64_t elapsed);
    // Update the stored ROM size after applying a soft patch.
    // If the new size is larger than the current buffer, reallocate the ROM buffer.
    void gbaUpdateRomSize(int size);
    int getCodeLength(int num);
    uint32_t gfxAlphaBlend(uint32_t color, uint32_t color2, int ca, int cb);
    void gfxAlphaBlend(uint32_t* ta, uint32_t* tb, int ca, int cb);
    void gfxClearArray(uint32_t* array);
    uint32_t gfxDecreaseBrightness(uint32_t color, int coeff);
    void gfxDecreaseBrightness(uint32_t* line, int coeff);
    void gfxDrawOBJWin(uint32_t* lineOBJWin);
    void gfxDrawPixel(uint32_t* dest, const uint8_t color, const uint16_t* palette, const uint32_t prio);
    void gfxDrawRotScreen(uint16_t control,
    uint16_t x_l, uint16_t x_h,
    uint16_t y_l, uint16_t y_h,
    uint16_t pa, uint16_t pb, uint16_t pc, uint16_t pd,
    int& currentX, int& currentY, uint32_t* line);
    void gfxDrawRotScreen16Bit(uint16_t control,
    uint16_t x_l, uint16_t x_h,
    uint16_t y_l, uint16_t y_h,
    uint16_t pa, uint16_t pb, uint16_t pc, uint16_t pd,
    int& currentX, int& currentY, uint32_t* line);
    void gfxDrawRotScreen16Bit160(uint16_t control,
    uint16_t x_l, uint16_t x_h,
    uint16_t y_l, uint16_t y_h,
    uint16_t pa, uint16_t pb, uint16_t pc, uint16_t pd,
    int& currentX, int& currentY, uint32_t* line);
    void gfxDrawRotScreen256(uint16_t control,
    uint16_t x_l, uint16_t x_h,
    uint16_t y_l, uint16_t y_h,
    uint16_t pa, uint16_t pb, uint16_t pc, uint16_t pd,
    int& currentX, int& currentY, uint32_t* line);
    void gfxDrawSprites(uint32_t* lineOBJ);
    // Reads one line of a background tile (gfxReadTile, gfxReadTilePal).
    typedef const TileLine (GBA::*TileReader)(const uint16_t*, const int, const size_t, uint16_t*, const uint32_t);
    template <TileReader readTile>
    void gfxDrawTextScreen(uint16_t control, uint16_t hofs, uint16_t vofs, uint32_t* line);
    void gfxDrawTextScreen(uint16_t control, uint16_t hofs, uint16_t vofs, uint32_t* line);
    void gfxDrawTile(const TileLine& tileLine, uint32_t* line);
    void gfxDrawTileClipped(const TileLine& tileLine, uint32_t* line, const int start, int w);
    uint32_t gfxIncreaseBrightness(uint32_t color, int coeff);
    void gfxIncreaseBrightness(uint32_t* line, int coeff);
    void gfxNewFrame();
    const TileLine gfxReadTile(const uint16_t* screenSource, const int yyy, const size_t charBankBaseOffset, uint16_t* palette, const uint32_t prio);
    const TileLine gfxReadTilePal(const uint16_t* screenSource, const int yyy, const size_t charBankBaseOffset, uint16_t* palette, const uint32_t prio);
    void gfxUpdateBG2X();
    void gfxUpdateBG2Y();
    void gfxUpdateBG3X();
    void gfxUpdateBG3Y();
    void gfxUpdateWindowY();
    int haltWakeCycles();
    int irqEntryCost();
    int irqMaturedDelay();
    bool isMultilineWithData(int i);
    bool isSaveGame();
    int lcdHDrawLen();
    void mode0RenderLine();
    void mode0RenderLineAll();
    void mode0RenderLineNoWindow();
    void mode1RenderLine();
    void mode1RenderLineAll();
    void mode1RenderLineNoWindow();
    void mode2RenderLine();
    void mode2RenderLineAll();
    void mode2RenderLineNoWindow();
    void mode3RenderLine();
    void mode3RenderLineAll();
    void mode3RenderLineNoWindow();
    void mode4RenderLine();
    void mode4RenderLineAll();
    void mode4RenderLineNoWindow();
    void mode5RenderLine();
    void mode5RenderLineAll();
    void mode5RenderLineNoWindow();
    void rtcEnable(bool e);
    void rtcEnableRumble(bool e);
    bool rtcIsEnabled();
    // defined(__LIBRETRO__)
    uint16_t rtcRead(uint32_t address);
    // !defined(__LIBRETRO__)
    void rtcReadGame(const uint8_t*& data);
    // !defined(__LIBRETRO__)
    void rtcReadGame(gzFile gzFile);
    void rtcReset();
    void rtcSaveGame(uint8_t*& data);
    void rtcSaveGame(gzFile gzFile);
    void rtcUpdateTime(int ticks);
    bool rtcWrite(uint32_t address, uint16_t value);
    uint32_t seed_gen(uint8_t upper, uint8_t seed, uint8_t* deadtable1, uint8_t* deadtable2);
    int32_t signExtend(uint32_t value, unsigned bits);
    void sramDelayedWrite(uint32_t address, uint8_t b);
    uint8_t sramRead(uint32_t address);
    void sramWrite(uint32_t address, uint8_t b);
    void thumb20(uint32_t opcode);
    void thumb21(uint32_t opcode);
    void thumb22(uint32_t opcode);
    void thumb23(uint32_t opcode);
    void thumb24(uint32_t opcode);
    void thumb25(uint32_t opcode);
    void thumb26(uint32_t opcode);
    void thumb27(uint32_t opcode);
    void thumb28(uint32_t opcode);
    void thumb29(uint32_t opcode);
    void thumb2A(uint32_t opcode);
    void thumb2B(uint32_t opcode);
    void thumb2C(uint32_t opcode);
    void thumb2D(uint32_t opcode);
    void thumb2E(uint32_t opcode);
    void thumb2F(uint32_t opcode);
    void thumb30(uint32_t opcode);
    void thumb31(uint32_t opcode);
    void thumb32(uint32_t opcode);
    void thumb33(uint32_t opcode);
    void thumb34(uint32_t opcode);
    void thumb35(uint32_t opcode);
    void thumb36(uint32_t opcode);
    void thumb37(uint32_t opcode);
    void thumb38(uint32_t opcode);
    void thumb39(uint32_t opcode);
    void thumb3A(uint32_t opcode);
    void thumb3B(uint32_t opcode);
    void thumb3C(uint32_t opcode);
    void thumb3D(uint32_t opcode);
    void thumb3E(uint32_t opcode);
    void thumb3F(uint32_t opcode);
    void thumb40_0(uint32_t opcode);
    void thumb40_1(uint32_t opcode);
    void thumb40_2(uint32_t opcode);
    void thumb40_3(uint32_t opcode);
    void thumb41_0(uint32_t opcode);
    void thumb41_1(uint32_t opcode);
    void thumb41_2(uint32_t opcode);
    void thumb41_3(uint32_t opcode);
    void thumb42_0(uint32_t opcode);
    void thumb42_1(uint32_t opcode);
    void thumb42_2(uint32_t opcode);
    void thumb42_3(uint32_t opcode);
    void thumb43_0(uint32_t opcode);
    void thumb43_1(uint32_t opcode);
    void thumb43_2(uint32_t opcode);
    void thumb43_3(uint32_t opcode);
    void thumb44_1(uint32_t opcode);
    void thumb44_2(uint32_t opcode);
    void thumb44_3(uint32_t opcode);
    void thumb45_0(uint32_t opcode);
    void thumb45_1(uint32_t opcode);
    void thumb45_2(uint32_t opcode);
    void thumb45_3(uint32_t opcode);
    void thumb46_0(uint32_t opcode);
    void thumb46_1(uint32_t opcode);
    void thumb46_2(uint32_t opcode);
    void thumb46_3(uint32_t opcode);
    void thumb47(uint32_t opcode);
    void thumb48(uint32_t opcode);
    void thumb50(uint32_t opcode);
    void thumb52(uint32_t opcode);
    void thumb54(uint32_t opcode);
    void thumb56(uint32_t opcode);
    void thumb58(uint32_t opcode);
    void thumb5A(uint32_t opcode);
    void thumb5C(uint32_t opcode);
    void thumb5E(uint32_t opcode);
    void thumb60(uint32_t opcode);
    void thumb68(uint32_t opcode);
    void thumb70(uint32_t opcode);
    void thumb78(uint32_t opcode);
    void thumb80(uint32_t opcode);
    void thumb88(uint32_t opcode);
    void thumb90(uint32_t opcode);
    void thumb98(uint32_t opcode);
    void thumbA0(uint32_t opcode);
    void thumbA8(uint32_t opcode);
    void thumbB0(uint32_t opcode);
    void thumbB4(uint32_t opcode);
    void thumbB5(uint32_t opcode);
    void thumbBC(uint32_t opcode);
    void thumbBD(uint32_t opcode);
    void thumbBreakpoint(uint32_t opcode);
    void thumbC0(uint32_t opcode);
    void thumbC8(uint32_t opcode);
    void thumbD0(uint32_t opcode);
    void thumbD1(uint32_t opcode);
    void thumbD2(uint32_t opcode);
    void thumbD3(uint32_t opcode);
    void thumbD4(uint32_t opcode);
    void thumbD5(uint32_t opcode);
    void thumbD6(uint32_t opcode);
    void thumbD7(uint32_t opcode);
    void thumbD8(uint32_t opcode);
    void thumbD9(uint32_t opcode);
    void thumbDA(uint32_t opcode);
    void thumbDB(uint32_t opcode);
    void thumbDC(uint32_t opcode);
    void thumbDD(uint32_t opcode);
    void thumbDF(uint32_t opcode);
    void thumbE0(uint32_t opcode);
    void thumbE8(VBAM_MAYBE_UNUSED uint32_t opcode);
    int thumbExecute();
    void thumbF0(uint32_t opcode);
    void thumbF4(uint32_t opcode);
    void thumbF8(uint32_t opcode);
    void thumbUnknownInsn(VBAM_MAYBE_UNUSED uint32_t opcode);
    void tileFillEntries(TileEntry &t, uint16_t value);
    int timerFreezeOffset();
    int timerPhaseBias();
    uint8_t toBCD(uint8_t value);
    uint8_t u8_lower_half(uint8_t value);
    uint8_t u8_upper_half(uint8_t value);
    void vbam_dbg_trace(int cat, const char* tag, long long cyc, int extra);
    int vbam_dbg_trace_cat_enabled(int cat);
    void videoCaptureLatch();
    void videoCaptureLineStart();

    // ---- state from gba.cpp
    bool debugger = false;
    int SWITicks = 0;
    int IRQTicks = 0;
    // "Recent IRQ" window: counts down after CPUInterrupt fires. While > 0,
    // the next IRQ delivery uses a shorter delay (real HW: back-to-back
    // IRQs in tight handler loops have minimal inter-IRQ latency).
    int IRQRecentTicks = 0;
    uint32_t mastercode = 0;
    int layerEnableDelay = 0;
    // The layers drawn: DISPCNT's, less those the user turned off
    // (coreOptions.layerSettings).
    int layerEnable = 0xff00;
    // Whether the player was told that the game called a BIOS function the HLE
    // BIOS lacks (CPUSoftwareInterrupt()).
    bool biosMessageShown = false;
    // The game's kind of battery memory (GBA_SAVE_*): the frontends'
    // choice (coreOptions.saveType) when CPUInit() is called, then what the
    // game is found to use; saved in states.
    int saveType = 0;
    // The cartridge clock's time (gbaRtc.cpp).
    struct tm gba_time;
    bool busPrefetch = false;
    bool busPrefetchEnable = false;
    uint32_t busPrefetchCount = 0;
    // legacy bitmask (kept for save/restore)
    int busPrefetchHalfwords = 0;
    // previous instruction's fractional prefetch progress
    int busPrefetchAccum = 0;
    // cycles accumulated toward next halfword
    int busPrefetchFrac = 0;
    int cpuDmaTicksToUpdate = 0;
    int cpuDmaCount = 0;
    bool cpuDmaRunning = false;
    uint32_t cpuDmaPC = 0;
    int dummyAddress = 0;
    uint32_t cpuDmaLatchData[4];
    uint32_t cpuDmaBusValue = 0;
    // PC of the instruction pending when the last DMA ran: the DMA's last
    // bus word is visible to open-bus reads for exactly one instruction
    // slot after the transfer (the reading pc sits one instruction width
    // past this one).
    uint32_t g_dmaOpenBusPC = 0xFFFFFFFF;
    // Attribution the generic doDMA path added to cpuAbsCycle for the current
    // transfer; the event-triggered charging revokes it (see the unified-clock
    // stall block).
    int g_dmaEventAttrib = 0;
    // Absolute-time (cpuAbsCycle-domain) stamp of the pending HBlank-DMA
    // activation, for the open-bus visibility window.
    int64_t g_hdmaActAbs = -1;
    // DMA3 video capture (start timing 3) is latched at the end of line 162.
    // While latched, lines 2..161 each trigger one transfer and line 162 clears
    // DMA3's enable bit; a capture armed mid-frame starts with the next frame.
    bool g_dma3VideoRunning = false;
    // Event-batch bookkeeping for the DMA bus-release window: g_eventBatchId
    // increments at each event service; a DMA that ran during event processing
    // tags the batch, and an open-bus read early in that batch (within the
    // bus-release window) still observes the DMA's last bus value.
    uint64_t g_eventBatchId = 0;
    uint64_t g_dmaFireBatchId = ~0ull;
    // Set when a DMA transfer ran; the first subsequent cart-bus access is
    // forced non-sequential (the DMA disturbed the cart address latch).
    bool g_dmaBrokeBurst = false;
    // Overshoot of the instruction in flight across the last event boundary.
    int g_eventBatchOvershoot = 0;
    // Set by CPUCheckDMA for event-triggered (HBlank/VBlank) DMA dispatch:
    // the DMA's bus grant waits for the in-flight instruction to complete.
    bool g_dmaEventTriggered = false;
    // Set by CPUCheckDMA() for a transfer started by a write to its control
    // register (start timing "immediately"): see the end of doDMA().
    bool g_dmaRegisterArmed = false;
    // first cart access after a DMA is non-seq
    bool g_dmaBreakSkipOne = false;
    // --- PPU/CPU VRAM bus-contention helpers -------------------------------------
    unsigned bgFetchMask = 0;
    int vramContentionCycles = 0;
    bool cpuBreakLoop = false;
    // persistent prefetch-depth carry (mGBA model)
    int cpuNextEvent = 0;
    bool intState = false;
    // =====================================================================
    bool stopState = false;
    bool holdState = false;
    int holdType = 0;
    // Cycle of the most recent live DISPSTAT read -- see gbaInline.h.
    // Explicit "armed" boolean rather than an INT64_MIN sentinel: avoids any
    // compiler-specific edge case around min-value sentinels (MSVC has been
    // particular historically about how `-9223372036854775808` is parsed as
    // negative-of-positive vs true negative literal). All arithmetic on the
    // cycle stamp happens on always-positive values.
    int64_t g_lastDispstatPollCycle = 0;
    bool g_haveLastDispstatPoll = false;
    bool cpuSramEnabled = true;
    bool cpuFlashEnabled = true;
    bool cpuEEPROMEnabled = true;
    bool cpuEEPROMSensorEnabled = false;
    uint32_t cpuPrefetch[2];
    int cpuTotalTicks = 0;
    // Monotonically-increasing absolute cycle count across the whole run.
    // Unlike cpuTotalTicks (which is reset to 0 at each dispatch boundary),
    // cpuAbsCycle accumulates forever. This gives live-read code, the
    // scheduler, and the new timer-model a single wall-clock source so
    // cycles between a "force-dispatch" TMxCNT_H write and the subsequent
    // live read aren't lost. Updated wherever cpuTotalTicks is.
    int64_t cpuAbsCycle = 0;
    // Absolute cycle at the start of the most recent HBlank-IRQ flag raise
    // (i.e. when DISPSTAT bit 1 was set during a scanline). Used by the
    // DISPCNT write handler to detect "spillover" cases where the HBlank
    // IRQ handler ran past the end of HBlank into HDraw of the next line --
    // in that case the write should be treated as if it had happened during
    // the original line's HBlank for BG-enable-delay-latch purposes.
    int64_t hblankIrqRaiseAbsCycle = -1;
    int hblankIrqRaiseVCount = -1;
    // cpuAbsCycle of the most recent live DISPSTAT read that observed the
    // HBlank flag set. A DISPCNT-enable write whose IRQ handler busy-waited
    // on the HBlank flag (`while (DISPSTAT & LCDC_HBL_FLAG)`) will have polled
    // after the current line's HBlank-IRQ raise; an "immediate" handler that
    // writes DISPCNT without polling will not. This distinction is physical
    // and latency-independent, unlike cycSinceIrq (which bakes in the IRQ
    // delivery latency). Used to classify the mid-frame BG-enable latch delay
    // and the wait+enable glitch in the video "Layer toggle 2" test.
    int64_t lastHblankPollCycle = -1;
    // Sub-cycle DISPSTAT alignment: cpuAbsCycle at which the next lcdTicks
    // transition is scheduled. When a DISPSTAT read happens after this
    // boundary but before the dispatch loop has processed the event, the
    // live read returns the post-transition value (HBlank flip / VCOUNT
    // advance) so polling loops detect the bit flip at the exact cycle
    // real HW would. Updated whenever lcdTicks is set/added.
    int64_t lcdNextEventAbsCycle = 0;
    // Wait+enable BG-glitch tracking. Set when a wait+enable HBlank-IRQ
    // handler writes DISPCNT during early HDraw of the next scanline.
    // Applied at render time as a per-pixel SPLICE: pixels left of the
    // computed splice column keep the backdrop output of the normal
    // render; pixels right of it are taken from a second BG-enabled
    // render. This avoids cross-call layerEnable state leakage.
    int pendingBgGlitchBits = 0;
    int pendingBgGlitchVCount = -1;
    int pendingBgGlitchSpliceCol = 0;
    // VCount of the most recent DISPCNT write that DISABLED a BG bit.
    // The wait+enable glitch only fires on real HW when the BG-enable
    // latch is still mid-drain from a recent disable (write line within
    // 2 of last disable).
    int lastBgDisableVCount = -100;
    // For each timer, the absolute cycle at which start(0->1) on TMxCNT_H last
    // happened, plus the reload value latched into the counter at that moment.
    // Live-reads compute counter = (reloadAtEnable + cycles_since_enable) mod
    // 0x10000 against these. Unset (and irrelevant) when the timer is off.
    int64_t timerEnableAbsCycle[4] = {0, 0, 0, 0};
    uint16_t timerReloadAtEnable[4] = {0, 0, 0, 0};
    // Absolute cycle of a TMxCNT_H disable write. The eager loop only
    // refreshes TMxD at dispatch boundaries, so the value it leaves behind
    // when a timer stops can be stale by up to the width of the stopping
    // instruction; the freeze must instead be computed from the live model
    // at the write commit point (see the disable paths in applyTimer).
    int64_t timerDisableAbsCycle[4] = {0, 0, 0, 0};
    // Pending post-handler charge armed by a halt-wake IRQ delivery; applied at
    // the handler's exception return (armIrqEnable false->true transition).
    int pendingWakeCharge = 0;
    // True while the innermost CPUUpdateFlags call originates from a real
    // mode switch (exception entry/return), as opposed to an MSR that only
    // alters flags/IRQ-disable within the current mode. Lets the halt-wake
    // epilogue charge distinguish a handler's true exception return from a
    // mid-handler nested-IRQ MSR enable.
    bool cpuModeSwitching = false;
    // A kSchedIrq dispatch that found IF&IE pending but could not deliver
    // (CPSR I-flag set inside a handler, or IME off) means the hardware IRQ
    // synchronization delay has already elapsed while delivery was blocked.
    // When the block lifts (exception return / IME write), the pending IRQ
    // is taken with only the short re-synchronization latency below (2, the
    // value at which every chained configuration of the suite's Timer
    // count-up tests matches hardware), not a fresh full delivery delay.
    //
    bool irqDelayMatured = false;
    // Period-1 enable edge case: a timer enabled with reload 0xFFFF (prescale 1)
    // overflows one cycle after enable, BEFORE a back-to-back reload rewrite
    // commits. The IRQ comes from that first overflow while the counter's zero
    // anchor is the second overflow (with the new reload), so the handler sees
    // the counter one tick lower than the normal IRQ latency. Armed per timer
    // at enable, consumed at the first overflow.
    uint8_t timerPeriod1Armed = 0;
    int profilingTicks = 0;
    int profilingTicksReload = 0;
#ifdef PROFILING
    profile_segment * profilSegment = NULL;
#endif
    uint8_t freezeWorkRAM[SIZE_WRAM];
    uint8_t freezeInternalRAM[SIZE_IRAM];
    uint8_t freezeVRAM[0x18000];
    uint8_t freezePRAM[SIZE_PRAM];
    uint8_t freezeOAM[SIZE_OAM];
    bool debugger_last;
    int lcdTicks = (coreOptions.useBios && !coreOptions.skipBios) ? 1008 : 208;
    uint8_t timerOnOffDelay = 0;
    uint16_t timer0Value = 0;
    bool timer0On = false;
    int timer0Ticks = 0;
    int timer0Reload = 0;
    int timer0ClockReload = 0;
    uint16_t timer1Value = 0;
    bool timer1On = false;
    int timer1Ticks = 0;
    int timer1Reload = 0;
    int timer1ClockReload = 0;
    uint16_t timer2Value = 0;
    bool timer2On = false;
    int timer2Ticks = 0;
    int timer2Reload = 0;
    int timer2ClockReload = 0;
    uint16_t timer3Value = 0;
    bool timer3On = false;
    int timer3Ticks = 0;
    int timer3Reload = 0;
    int timer3ClockReload = 0;
    uint32_t dma0Source = 0;
    uint32_t dma0Dest = 0;
    uint32_t dma1Source = 0;
    uint32_t dma1Dest = 0;
    uint32_t dma2Source = 0;
    uint32_t dma2Dest = 0;
    uint32_t dma3Source = 0;
    uint32_t dma3Dest = 0;
    // Counts latched at the moment DMAxCTL is written with the enable bit set.
    // GBA hardware latches source, destination, *and* count when a transfer is
    // scheduled, so later writes to DMAxCNT_L from an IRQ handler do not affect
    // a queued vblank/hblank DMA. Using the live DMxCNT_L register at run time
    // lets such writes corrupt the queued count (observed as partial portrait
    // tile copies in Sangokushi Eiketsuden).
    uint32_t dma0Count = 0;
    uint32_t dma1Count = 0;
    uint32_t dma2Count = 0;
    uint32_t dma3Count = 0;
    void (GBA::*cpuSaveGameFunc)(uint32_t, uint8_t) = &GBA::flashSaveDecide;
    void (GBA::*renderLine)() = &GBA::mode0RenderLine;
    bool fxOn = false;
    bool windowOn = false;
    // Per-window vertical activation state. Set true when VCOUNT reaches
    // WINxV's Y1 (top), cleared when VCOUNT reaches Y2 (bottom). Persists
    // across scanlines AND across frames -- if Y2 is offscreen (> 227) the
    // window stays active indefinitely until Y2 is finally reached on some
    // future frame. This is the "window offscreen reset" hardware quirk.
    bool winYActive0 = false;
    bool winYActive1 = false;
    int frameCount = 0;
    char g_buffer[1024];
    uint32_t lastTime = 0;
    int g_count = 0;
    int capture = 0;
    int capturePrevious = 0;
    int captureNumber = 0;
    int armOpcodeCount = 0;
    int thumbOpcodeCount = 0;
    uint8_t memoryWait[16] = { 0, 0, 2, 0, 0, 0, 0, 0, 4, 4, 4, 4, 4, 4, 4, 0 };
    uint8_t memoryWait32[16] = { 0, 0, 5, 0, 0, 1, 1, 0, 7, 7, 9, 9, 13, 13, 4, 0 };
    uint8_t memoryWaitSeq[16] = { 0, 0, 2, 0, 0, 0, 0, 0, 2, 2, 4, 4, 8, 8, 4, 0 };
    uint8_t memoryWaitSeq32[16] = { 0, 0, 5, 0, 0, 1, 1, 0, 5, 5, 9, 9, 17, 17, 4, 0 };
    GBAMatrix_t stateMatrix;
    // The videoMemoryWait constants are used to add some waitstates
    // if the opcode access video memory data outside of vblank/hblank
    // It seems to happen on only one ticks for each pixel.
    // Not used for now (too problematic with current code).
    //const uint8_t videoMemoryWait[16] =
    //  {0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    uint8_t biosProtected[4];
    bool cpuBiosSwapped = false;
    bool no_cartridge = false;
    // Whether the BIOS file runs from its start: without a cartridge there is
    // nothing to skip to.
    bool StartsInBios() const
    {
        return coreOptions.useBios && (!coreOptions.skipBios || no_cartridge);
    }
    // Where the built-in BIOS starts without a cartridge: what receives a
    // program from the first player on a link cable (biosCalls.c), or else from
    // a GameCube (joyBoot.s).
    uint32_t NoCartridgeStart() const;
    static constexpr uint32_t kJoyBootAddress = 0x800;
    uint32_t myROM[173] = {
    0xEA000006,
    0xEA000093,
    0xEA000006,
    0x00000000,
    0x00000000,
    0x00000000,
    0xEA000088,
    0x00000000,
    0xE3A00302,
    0xE1A0F000,
    0xE92D5800,
    0xE55EC002,
    0xE28FB03C,
    0xE79BC10C,
    0xE14FB000,
    0xE92D0800,
    0xE20BB080,
    0xE38BB01F,
    0xE129F00B,
    0xE92D4004,
    0xE1A0E00F,
    0xE12FFF1C,
    0xE8BD4004,
    0xE3A0C0D3,
    0xE129F00C,
    0xE8BD0800,
    0xE169F00B,
    0xE8BD5800,
    0xE1B0F00E,
    0x0000009C,
    0x0000009C,
    0x0000009C,
    0x0000009C,
    0x000001F8,
    0x000001F0,
    0x000000AC,
    0x000000A0,
    0x000000FC,
    0x00000168,
    0xE12FFF1E,
    0xE1A03000,
    0xE1A00001,
    0xE1A01003,
    0xE2113102,
    0x42611000,
    0xE033C040,
    0x22600000,
    0xE1B02001,
    0xE15200A0,
    0x91A02082,
    0x3AFFFFFC,
    0xE1500002,
    0xE0A33003,
    0x20400002,
    0xE1320001,
    0x11A020A2,
    0x1AFFFFF9,
    0xE1A01000,
    0xE1A00003,
    0xE1B0C08C,
    0x22600000,
    0x42611000,
    0xE12FFF1E,
    0xE92D0010,
    0xE1A0C000,
    0xE3A01001,
    0xE1500001,
    0x81A000A0,
    0x81A01081,
    0x8AFFFFFB,
    0xE1A0000C,
    0xE1A04001,
    0xE3A03000,
    0xE1A02001,
    0xE15200A0,
    0x91A02082,
    0x3AFFFFFC,
    0xE1500002,
    0xE0A33003,
    0x20400002,
    0xE1320001,
    0x11A020A2,
    0x1AFFFFF9,
    0xE0811003,
    0xE1B010A1,
    0xE1510004,
    0x3AFFFFEE,
    0xE1A00004,
    0xE8BD0010,
    0xE12FFF1E,
    0xE0010090,
    0xE1A01741,
    0xE2611000,
    0xE3A030A9,
    0xE0030391,
    0xE1A03743,
    0xE2833E39,
    0xE0030391,
    0xE1A03743,
    0xE2833C09,
    0xE283301C,
    0xE0030391,
    0xE1A03743,
    0xE2833C0F,
    0xE28330B6,
    0xE0030391,
    0xE1A03743,
    0xE2833C16,
    0xE28330AA,
    0xE0030391,
    0xE1A03743,
    0xE2833A02,
    0xE2833081,
    0xE0030391,
    0xE1A03743,
    0xE2833C36,
    0xE2833051,
    0xE0030391,
    0xE1A03743,
    0xE2833CA2,
    0xE28330F9,
    0xE0000093,
    0xE1A00840,
    0xE12FFF1E,
    0xE3A00001,
    0xE3A01001,
    0xE92D4010,
    0xE3A03000,
    0xE3A04001,
    0xE3500000,
    0x1B000004,
    0xE5CC3301,
    0xEB000002,
    0x0AFFFFFC,
    0xE8BD4010,
    0xE12FFF1E,
    0xE3A0C301,
    0xE5CC3208,
    0xE15C20B8,
    0xE0110002,
    0x10222000,
    0x114C20B8,
    0xE5CC4208,
    0xE12FFF1E,
    0xE92D500F,
    0xE3A00301,
    0xE1A0E00F,
    0xE510F004,
    0xE8BD500F,
    0xE25EF004,
    0xE59FD044,
    0xE92D5000,
    0xE14FC000,
    0xE10FE000,
    0xE92D5000,
    0xE3A0C302,
    0xE5DCE09C,
    0xE35E00A5,
    0x1A000004,
    0x05DCE0B4,
    0x021EE080,
    0xE28FE004,
    0x159FF018,
    0x059FF018,
    0xE59FD018,
    0xE8BD5000,
    0xE169F00C,
    0xE8BD5000,
    0xE25EF004,
    0x03007FF0,
    0x09FE2000,
    0x09FFC000,
    0x03007FE0
};
    variable_desc saveGameStruct[116] = {
    { &DISPCNT, sizeof(uint16_t) },
    { &DISPSTAT, sizeof(uint16_t) },
    { &VCOUNT, sizeof(uint16_t) },
    { &BG0CNT, sizeof(uint16_t) },
    { &BG1CNT, sizeof(uint16_t) },
    { &BG2CNT, sizeof(uint16_t) },
    { &BG3CNT, sizeof(uint16_t) },
    { &BG0HOFS, sizeof(uint16_t) },
    { &BG0VOFS, sizeof(uint16_t) },
    { &BG1HOFS, sizeof(uint16_t) },
    { &BG1VOFS, sizeof(uint16_t) },
    { &BG2HOFS, sizeof(uint16_t) },
    { &BG2VOFS, sizeof(uint16_t) },
    { &BG3HOFS, sizeof(uint16_t) },
    { &BG3VOFS, sizeof(uint16_t) },
    { &BG2PA, sizeof(uint16_t) },
    { &BG2PB, sizeof(uint16_t) },
    { &BG2PC, sizeof(uint16_t) },
    { &BG2PD, sizeof(uint16_t) },
    { &BG2X_L, sizeof(uint16_t) },
    { &BG2X_H, sizeof(uint16_t) },
    { &BG2Y_L, sizeof(uint16_t) },
    { &BG2Y_H, sizeof(uint16_t) },
    { &BG3PA, sizeof(uint16_t) },
    { &BG3PB, sizeof(uint16_t) },
    { &BG3PC, sizeof(uint16_t) },
    { &BG3PD, sizeof(uint16_t) },
    { &BG3X_L, sizeof(uint16_t) },
    { &BG3X_H, sizeof(uint16_t) },
    { &BG3Y_L, sizeof(uint16_t) },
    { &BG3Y_H, sizeof(uint16_t) },
    { &WIN0H, sizeof(uint16_t) },
    { &WIN1H, sizeof(uint16_t) },
    { &WIN0V, sizeof(uint16_t) },
    { &WIN1V, sizeof(uint16_t) },
    { &WININ, sizeof(uint16_t) },
    { &WINOUT, sizeof(uint16_t) },
    { &MOSAIC, sizeof(uint16_t) },
    { &BLDMOD, sizeof(uint16_t) },
    { &COLEV, sizeof(uint16_t) },
    { &COLY, sizeof(uint16_t) },
    { &DM0SAD_L, sizeof(uint16_t) },
    { &DM0SAD_H, sizeof(uint16_t) },
    { &DM0DAD_L, sizeof(uint16_t) },
    { &DM0DAD_H, sizeof(uint16_t) },
    { &DM0CNT_L, sizeof(uint16_t) },
    { &DM0CNT_H, sizeof(uint16_t) },
    { &DM1SAD_L, sizeof(uint16_t) },
    { &DM1SAD_H, sizeof(uint16_t) },
    { &DM1DAD_L, sizeof(uint16_t) },
    { &DM1DAD_H, sizeof(uint16_t) },
    { &DM1CNT_L, sizeof(uint16_t) },
    { &DM1CNT_H, sizeof(uint16_t) },
    { &DM2SAD_L, sizeof(uint16_t) },
    { &DM2SAD_H, sizeof(uint16_t) },
    { &DM2DAD_L, sizeof(uint16_t) },
    { &DM2DAD_H, sizeof(uint16_t) },
    { &DM2CNT_L, sizeof(uint16_t) },
    { &DM2CNT_H, sizeof(uint16_t) },
    { &DM3SAD_L, sizeof(uint16_t) },
    { &DM3SAD_H, sizeof(uint16_t) },
    { &DM3DAD_L, sizeof(uint16_t) },
    { &DM3DAD_H, sizeof(uint16_t) },
    { &DM3CNT_L, sizeof(uint16_t) },
    { &DM3CNT_H, sizeof(uint16_t) },
    { &TM0D, sizeof(uint16_t) },
    { &TM0CNT, sizeof(uint16_t) },
    { &TM1D, sizeof(uint16_t) },
    { &TM1CNT, sizeof(uint16_t) },
    { &TM2D, sizeof(uint16_t) },
    { &TM2CNT, sizeof(uint16_t) },
    { &TM3D, sizeof(uint16_t) },
    { &TM3CNT, sizeof(uint16_t) },
    { &P1, sizeof(uint16_t) },
    { &IE, sizeof(uint16_t) },
    { &IF, sizeof(uint16_t) },
    { &IME, sizeof(uint16_t) },
    { &holdState, sizeof(bool) },
    { &holdType, sizeof(int) },
    { &lcdTicks, sizeof(int) },
    { &timer0On, sizeof(bool) },
    { &timer0Ticks, sizeof(int) },
    { &timer0Reload, sizeof(int) },
    { &timer0ClockReload, sizeof(int) },
    { &timer1On, sizeof(bool) },
    { &timer1Ticks, sizeof(int) },
    { &timer1Reload, sizeof(int) },
    { &timer1ClockReload, sizeof(int) },
    { &timer2On, sizeof(bool) },
    { &timer2Ticks, sizeof(int) },
    { &timer2Reload, sizeof(int) },
    { &timer2ClockReload, sizeof(int) },
    { &timer3On, sizeof(bool) },
    { &timer3Ticks, sizeof(int) },
    { &timer3Reload, sizeof(int) },
    { &timer3ClockReload, sizeof(int) },
    { &dma0Source, sizeof(uint32_t) },
    { &dma0Dest, sizeof(uint32_t) },
    { &dma1Source, sizeof(uint32_t) },
    { &dma1Dest, sizeof(uint32_t) },
    { &dma2Source, sizeof(uint32_t) },
    { &dma2Dest, sizeof(uint32_t) },
    { &dma3Source, sizeof(uint32_t) },
    { &dma3Dest, sizeof(uint32_t) },
    { &fxOn, sizeof(bool) },
    { &windowOn, sizeof(bool) },
    { &N_FLAG, sizeof(bool) },
    { &C_FLAG, sizeof(bool) },
    { &Z_FLAG, sizeof(bool) },
    { &V_FLAG, sizeof(bool) },
    { &armState, sizeof(bool) },
    { &armIrqEnable, sizeof(bool) },
    { &armNextPC, sizeof(uint32_t) },
    { &armMode, sizeof(int) },
    { &saveType, sizeof(int) },
    { NULL, 0 }
};
    variable_desc saveGameTimingStruct[71] = {
    { &cpuNextEvent, sizeof(int) },
    { &cpuTotalTicks, sizeof(int) },
    { &cpuAbsCycle, sizeof(int64_t) },
    { &cpuDmaTicksToUpdate, sizeof(int) },
    { &cpuPrefetch[0], sizeof(uint32_t) * 2 },
    { &intState, sizeof(bool) },
    { &irqDelayMatured, sizeof(bool) },
    { &cpuModeSwitching, sizeof(bool) },
    { &IRQRecentTicks, sizeof(int) },
    { &SWITicks, sizeof(int) },
    { &pendingWakeCharge, sizeof(int) },
    { &busPrefetch, sizeof(bool) },
    { &busPrefetchEnable, sizeof(bool) },
    { &busPrefetchCount, sizeof(uint32_t) },
    { &busPrefetchHalfwords, sizeof(int) },
    { &busPrefetchAccum, sizeof(int) },
    { &busPrefetchFrac, sizeof(int) },
    { &layerEnableDelay, sizeof(int) },
    { &bgFetchMask, sizeof(unsigned) },
    { &vramContentionCycles, sizeof(int) },
    { &g_dmaRegisterArmed, sizeof(bool) },
    { &g_dmaBreakSkipOne, sizeof(bool) },
    { &g_dmaBrokeBurst, sizeof(bool) },
    { &g_dmaEventTriggered, sizeof(bool) },
    { &g_dmaEventAttrib, sizeof(int) },
    { &g_dmaOpenBusPC, sizeof(uint32_t) },
    { &g_eventBatchOvershoot, sizeof(int) },
    { &g_dmaFireBatchId, sizeof(uint64_t) },
    { &g_eventBatchId, sizeof(uint64_t) },
    { &g_hdmaActAbs, sizeof(int64_t) },
    { &dma0Count, sizeof(uint32_t) },
    { &dma1Count, sizeof(uint32_t) },
    { &dma2Count, sizeof(uint32_t) },
    { &dma3Count, sizeof(uint32_t) },
    { &g_haveLastDispstatPoll, sizeof(bool) },
    { &g_lastDispstatPollCycle, sizeof(int64_t) },
    { &hblankIrqRaiseVCount, sizeof(int) },
    { &hblankIrqRaiseAbsCycle, sizeof(int64_t) },
    { &lastHblankPollCycle, sizeof(int64_t) },
    { &lcdNextEventAbsCycle, sizeof(int64_t) },
    { &lastBgDisableVCount, sizeof(int) },
    { &pendingBgGlitchBits, sizeof(int) },
    { &pendingBgGlitchVCount, sizeof(int) },
    { &pendingBgGlitchSpliceCol, sizeof(int) },
    { &timerOnOffDelay, sizeof(uint8_t) },
    { &timerPeriod1Armed, sizeof(uint8_t) },
    { &timer0Value, sizeof(uint16_t) },
    { &timer1Value, sizeof(uint16_t) },
    { &timer2Value, sizeof(uint16_t) },
    { &timer3Value, sizeof(uint16_t) },
    { &timerReloadAtEnable[0], sizeof(uint16_t) * 4 },
    { &timerEnableAbsCycle[0], sizeof(int64_t) * 4 },
    { &timerDisableAbsCycle[0], sizeof(int64_t) * 4 },
    { &winYActive0, sizeof(bool) },
    { &winYActive1, sizeof(bool) },
    { &gfxBG2X, sizeof(int) },
    { &gfxBG2Y, sizeof(int) },
    { &gfxBG3X, sizeof(int) },
    { &gfxBG3Y, sizeof(int) },
    { &frameCount, sizeof(int) },
    
    
    { &g_line0[0], sizeof(uint32_t) * 240 },
    { &g_line1[0], sizeof(uint32_t) * 240 },
    { &g_line2[0], sizeof(uint32_t) * 240 },
    { &g_line3[0], sizeof(uint32_t) * 240 },
    { &g_lineOBJ[0], sizeof(uint32_t) * 240 },
    { &g_lineOBJWin[0], sizeof(uint32_t) * 240 },
    { &g_lineMix[0], sizeof(uint32_t) * 240 },
    { &gfxInWin0[0], sizeof(bool) * 240 },
    { &gfxInWin1[0], sizeof(bool) * 240 },
    { &lineOBJpixleft[0], sizeof(int) * 128 },
    { NULL, 0 }
};
    int romSize = SIZE_ROM;
    int pristineRomSize = 0;
    uint8_t cpuBitsSet[256];
    uint8_t cpuLowestBitSet[256];
    uint32_t joy;
    bool has_frames;

    // ---- state from gbaGlobals.cpp
    int oldreg[18];
    char oldbuffer[10];
    reg_pair reg[45];
    memoryMap map[256];
    bool ioReadable[0x400];
    bool N_FLAG = 0;
    bool C_FLAG = 0;
    bool Z_FLAG = 0;
    bool V_FLAG = 0;
    bool armState = true;
    bool armIrqEnable = true;
    uint32_t armNextPC = 0x00000000;
    int armMode = 0x1f;
    uint32_t stop = 0x08000568;
    // Joybus
    bool gba_joybus_enabled = false;
    bool gba_joybus_active = false;
    // What the game last wrote to JOY_TRANS_L/H. Those registers read back
    // as 0, so this is where the JOY bus link gets the word it sends in
    // answer to the host's READ command.
    uint16_t joy_trans[2] = { 0, 0 };
    // this is an optional hack to change the backdrop/background color:
    // -1: disabled
    // 0x0000 to 0x7FFF: set custom 15 bit color
    int customBackdropColor = -1;
    GBAMatrix_t GBAMatrix;
    uint8_t * g_rom = 0;
    uint8_t * g_rom2 = 0;
    uint8_t * g_internalRAM = 0;
    uint8_t * g_workRAM = 0;
    uint8_t * g_paletteRAM = 0;
    uint8_t * g_vram = 0;
    uint8_t * g_oam = 0;
    // OAM snapshot used by the sprite renderer. Refreshed at the start of each
    // scanline's HBlank so that CPU writes to OAM during HBlank (e.g. via VCOUNT
    // or HBlank IRQ handlers) only become visible to the renderer on the
    // scanline AFTER the next one — matching real-HW sprite-prefetch behavior.
    uint8_t * g_oamShadow = 0;
    uint8_t * g_ioMem = 0;
    uint16_t DISPCNT = 0x0080;
    uint16_t DISPSTAT = 0x0000;
    uint16_t VCOUNT = 0x0000;
    uint16_t BG0CNT = 0x0000;
    uint16_t BG1CNT = 0x0000;
    uint16_t BG2CNT = 0x0000;
    uint16_t BG3CNT = 0x0000;
    uint16_t BG0HOFS = 0x0000;
    uint16_t BG0VOFS = 0x0000;
    uint16_t BG1HOFS = 0x0000;
    uint16_t BG1VOFS = 0x0000;
    uint16_t BG2HOFS = 0x0000;
    uint16_t BG2VOFS = 0x0000;
    uint16_t BG3HOFS = 0x0000;
    uint16_t BG3VOFS = 0x0000;
    uint16_t BG2PA = 0x0100;
    uint16_t BG2PB = 0x0000;
    uint16_t BG2PC = 0x0000;
    uint16_t BG2PD = 0x0100;
    uint16_t BG2X_L = 0x0000;
    uint16_t BG2X_H = 0x0000;
    uint16_t BG2Y_L = 0x0000;
    uint16_t BG2Y_H = 0x0000;
    uint16_t BG3PA = 0x0100;
    uint16_t BG3PB = 0x0000;
    uint16_t BG3PC = 0x0000;
    uint16_t BG3PD = 0x0100;
    uint16_t BG3X_L = 0x0000;
    uint16_t BG3X_H = 0x0000;
    uint16_t BG3Y_L = 0x0000;
    uint16_t BG3Y_H = 0x0000;
    uint16_t WIN0H = 0x0000;
    uint16_t WIN1H = 0x0000;
    uint16_t WIN0V = 0x0000;
    uint16_t WIN1V = 0x0000;
    uint16_t WININ = 0x0000;
    uint16_t WINOUT = 0x0000;
    uint16_t MOSAIC = 0x0000;
    uint16_t BLDMOD = 0x0000;
    uint16_t COLEV = 0x0000;
    uint16_t COLY = 0x0000;
    uint16_t DM0SAD_L = 0x0000;
    uint16_t DM0SAD_H = 0x0000;
    uint16_t DM0DAD_L = 0x0000;
    uint16_t DM0DAD_H = 0x0000;
    uint16_t DM0CNT_L = 0x0000;
    uint16_t DM0CNT_H = 0x0000;
    uint16_t DM1SAD_L = 0x0000;
    uint16_t DM1SAD_H = 0x0000;
    uint16_t DM1DAD_L = 0x0000;
    uint16_t DM1DAD_H = 0x0000;
    uint16_t DM1CNT_L = 0x0000;
    uint16_t DM1CNT_H = 0x0000;
    uint16_t DM2SAD_L = 0x0000;
    uint16_t DM2SAD_H = 0x0000;
    uint16_t DM2DAD_L = 0x0000;
    uint16_t DM2DAD_H = 0x0000;
    uint16_t DM2CNT_L = 0x0000;
    uint16_t DM2CNT_H = 0x0000;
    uint16_t DM3SAD_L = 0x0000;
    uint16_t DM3SAD_H = 0x0000;
    uint16_t DM3DAD_L = 0x0000;
    uint16_t DM3DAD_H = 0x0000;
    uint16_t DM3CNT_L = 0x0000;
    uint16_t DM3CNT_H = 0x0000;
    uint16_t TM0D = 0x0000;
    uint16_t TM0CNT = 0x0000;
    uint16_t TM1D = 0x0000;
    uint16_t TM1CNT = 0x0000;
    uint16_t TM2D = 0x0000;
    uint16_t TM2CNT = 0x0000;
    uint16_t TM3D = 0x0000;
    uint16_t TM3CNT = 0x0000;
    uint16_t P1 = 0xFFFF;
    uint16_t IE = 0x0000;
    uint16_t IF = 0x0000;
    uint16_t IME = 0x0000;

    // ---- state from gbaCpuArm.cpp
    int armClockTicks;

    // ---- state from gbaCpuThumb.cpp
    int thumbClockTicks;

    // ---- state from gbaGfx.cpp
    int g_coeff[32] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16
};
    uint32_t g_line0[240];
    uint32_t g_line1[240];
    uint32_t g_line2[240];
    uint32_t g_line3[240];
    uint32_t g_lineOBJ[240];
    uint32_t g_lineOBJWin[240];
    uint32_t g_lineMix[240];
    bool gfxInWin0[240];
    bool gfxInWin1[240];
    int lineOBJpixleft[128];
    int gfxBG2X = 0;
    int gfxBG2Y = 0;
    int gfxBG3X = 0;
    int gfxBG3Y = 0;

    // ---- state from gbaEeprom.cpp
    int eepromMode = EEPROM_IDLE;
    int eepromByte = 0;
    int eepromBits = 0;
    int eepromAddress = 0;
    // defined(__LIBRETRO__)
    uint8_t eepromData[SIZE_EEPROM_8K];
    uint8_t eepromBuffer[16];
    bool eepromInUse = false;
    int eepromSize = SIZE_EEPROM_512;
    uint32_t eepromMask = 0;
    variable_desc eepromSaveData[8] = {
    { &eepromMode, sizeof(int) },
    { &eepromByte, sizeof(int) },
    { &eepromBits, sizeof(int) },
    { &eepromAddress, sizeof(int) },
    { &eepromInUse, sizeof(bool) },
    { &eepromData[0], SIZE_EEPROM_512 },
    { &eepromBuffer[0], 16 },
    { NULL, 0 }
};

    // ---- state from gbaFlash.cpp
    // defined(__LIBRETRO__)
    uint8_t flashSaveMemory[SIZE_FLASH1M];
    int flashState = FLASH_READ_ARRAY;
    int flashReadState = FLASH_READ_ARRAY;
    int g_flashSize = SIZE_FLASH512;
    int flashDeviceID = 0x1b;
    int flashManufacturerID = 0x32;
    int flashBank = 0;
    variable_desc flashSaveData3[6] = {
    { &flashState, sizeof(int) },
    { &flashReadState, sizeof(int) },
    { &g_flashSize, sizeof(int) },
    { &flashBank, sizeof(int) },
    { &flashSaveMemory[0], SIZE_FLASH1M },
    { NULL, 0 }
};
    // !__LIBRETRO__
    variable_desc flashSaveData[4] = {
    { &flashState, sizeof(int) },
    { &flashReadState, sizeof(int) },
    { &flashSaveMemory[0], SIZE_FLASH512 },
    { NULL, 0 }
};
    variable_desc flashSaveData2[5] = {
    { &flashState, sizeof(int) },
    { &flashReadState, sizeof(int) },
    { &g_flashSize, sizeof(int) },
    { &flashSaveMemory[0], SIZE_FLASH1M },
    { NULL, 0 }
};

    // ---- state from gbaRtc.cpp
    RTCCLOCKDATA rtcClockData;
    bool rtcClockEnabled = true;
    bool rtcRumbleEnabled = false;
    uint32_t countTicks = 0;

    // ---- state from gbaCheats.cpp
    CheatsData cheatsList[MAX_CHEATS];
    int cheatsNumber = 0;
    uint32_t rompatch2addr[4];
    uint16_t rompatch2val[4];
    uint16_t rompatch2oldval[4];
    uint8_t cheatsCBASeedBuffer[0x30];
    uint32_t cheatsCBASeed[4];
    uint32_t cheatsCBATemporaryValue = 0;
    uint16_t cheatsCBATable[256];
    bool cheatsCBATableGenerated = false;
    uint16_t super = 0;
    uint8_t cheatsCBACurrentSeed[12] = {
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00
};
    uint32_t seeds_v1[4];
    uint32_t seeds_v3[4];
    //seed tables for AR v1
    uint8_t v1_deadtable1[256] = {
    0x31, 0x1C, 0x23, 0xE5, 0x89, 0x8E, 0xA1, 0x37, 0x74, 0x6D, 0x67, 0xFC, 0x1F, 0xC0, 0xB1, 0x94,
    0x3B, 0x05, 0x56, 0x86, 0x00, 0x24, 0xF0, 0x17, 0x72, 0xA2, 0x3D, 0x1B, 0xE3, 0x17, 0xC5, 0x0B,
    0xB9, 0xE2, 0xBD, 0x58, 0x71, 0x1B, 0x2C, 0xFF, 0xE4, 0xC9, 0x4C, 0x5E, 0xC9, 0x55, 0x33, 0x45,
    0x7C, 0x3F, 0xB2, 0x51, 0xFE, 0x10, 0x7E, 0x75, 0x3C, 0x90, 0x8D, 0xDA, 0x94, 0x38, 0xC3, 0xE9,
    0x95, 0xEA, 0xCE, 0xA6, 0x06, 0xE0, 0x4F, 0x3F, 0x2A, 0xE3, 0x3A, 0xE4, 0x43, 0xBD, 0x7F, 0xDA,
    0x55, 0xF0, 0xEA, 0xCB, 0x2C, 0xA8, 0x47, 0x61, 0xA0, 0xEF, 0xCB, 0x13, 0x18, 0x20, 0xAF, 0x3E,
    0x4D, 0x9E, 0x1E, 0x77, 0x51, 0xC5, 0x51, 0x20, 0xCF, 0x21, 0xF9, 0x39, 0x94, 0xDE, 0xDD, 0x79,
    0x4E, 0x80, 0xC4, 0x9D, 0x94, 0xD5, 0x95, 0x01, 0x27, 0x27, 0xBD, 0x6D, 0x78, 0xB5, 0xD1, 0x31,
    0x6A, 0x65, 0x74, 0x74, 0x58, 0xB3, 0x7C, 0xC9, 0x5A, 0xED, 0x50, 0x03, 0xC4, 0xA2, 0x94, 0x4B,
    0xF0, 0x58, 0x09, 0x6F, 0x3E, 0x7D, 0xAE, 0x7D, 0x58, 0xA0, 0x2C, 0x91, 0xBB, 0xE1, 0x70, 0xEB,
    0x73, 0xA6, 0x9A, 0x44, 0x25, 0x90, 0x16, 0x62, 0x53, 0xAE, 0x08, 0xEB, 0xDC, 0xF0, 0xEE, 0x77,
    0xC2, 0xDE, 0x81, 0xE8, 0x30, 0x89, 0xDB, 0xFE, 0xBC, 0xC2, 0xDF, 0x26, 0xE9, 0x8B, 0xD6, 0x93,
    0xF0, 0xCB, 0x56, 0x90, 0xC0, 0x46, 0x68, 0x15, 0x43, 0xCB, 0xE9, 0x98, 0xE3, 0xAF, 0x31, 0x25,
    0x4D, 0x7B, 0xF3, 0xB1, 0x74, 0xE2, 0x64, 0xAC, 0xD9, 0xF6, 0xA0, 0xD5, 0x0B, 0x9B, 0x49, 0x52,
    0x69, 0x3B, 0x71, 0x00, 0x2F, 0xBB, 0xBA, 0x08, 0xB1, 0xAE, 0xBB, 0xB3, 0xE1, 0xC9, 0xA6, 0x7F,
    0x17, 0x97, 0x28, 0x72, 0x12, 0x6E, 0x91, 0xAE, 0x3A, 0xA2, 0x35, 0x46, 0x27, 0xF8, 0x12, 0x50
};
    uint8_t v1_deadtable2[256] = {
    0xD8, 0x65, 0x04, 0xC2, 0x65, 0xD5, 0xB0, 0x0C, 0xDF, 0x9D, 0xF0, 0xC3, 0x9A, 0x17, 0xC9, 0xA6,
    0xE1, 0xAC, 0x0D, 0x14, 0x2F, 0x3C, 0x2C, 0x87, 0xA2, 0xBF, 0x4D, 0x5F, 0xAC, 0x2D, 0x9D, 0xE1,
    0x0C, 0x9C, 0xE7, 0x7F, 0xFC, 0xA8, 0x66, 0x59, 0xAC, 0x18, 0xD7, 0x05, 0xF0, 0xBF, 0xD1, 0x8B,
    0x35, 0x9F, 0x59, 0xB4, 0xBA, 0x55, 0xB2, 0x85, 0xFD, 0xB1, 0x72, 0x06, 0x73, 0xA4, 0xDB, 0x48,
    0x7B, 0x5F, 0x67, 0xA5, 0x95, 0xB9, 0xA5, 0x4A, 0xCF, 0xD1, 0x44, 0xF3, 0x81, 0xF5, 0x6D, 0xF6,
    0x3A, 0xC3, 0x57, 0x83, 0xFA, 0x8E, 0x15, 0x2A, 0xA2, 0x04, 0xB2, 0x9D, 0xA8, 0x0D, 0x7F, 0xB8,
    0x0F, 0xF6, 0xAC, 0xBE, 0x97, 0xCE, 0x16, 0xE6, 0x31, 0x10, 0x60, 0x16, 0xB5, 0x83, 0x45, 0xEE,
    0xD7, 0x5F, 0x2C, 0x08, 0x58, 0xB1, 0xFD, 0x7E, 0x79, 0x00, 0x34, 0xAD, 0xB5, 0x31, 0x34, 0x39,
    0xAF, 0xA8, 0xDD, 0x52, 0x6A, 0xB0, 0x60, 0x35, 0xB8, 0x1D, 0x52, 0xF5, 0xF5, 0x30, 0x00, 0x7B,
    0xF4, 0xBA, 0x03, 0xCB, 0x3A, 0x84, 0x14, 0x8A, 0x6A, 0xEF, 0x21, 0xBD, 0x01, 0xD8, 0xA0, 0xD4,
    0x43, 0xBE, 0x23, 0xE7, 0x76, 0x27, 0x2C, 0x3F, 0x4D, 0x3F, 0x43, 0x18, 0xA7, 0xC3, 0x47, 0xA5,
    0x7A, 0x1D, 0x02, 0x55, 0x09, 0xD1, 0xFF, 0x55, 0x5E, 0x17, 0xA0, 0x56, 0xF4, 0xC9, 0x6B, 0x90,
    0xB4, 0x80, 0xA5, 0x07, 0x22, 0xFB, 0x22, 0x0D, 0xD9, 0xC0, 0x5B, 0x08, 0x35, 0x05, 0xC1, 0x75,
    0x4F, 0xD0, 0x51, 0x2D, 0x2E, 0x5E, 0x69, 0xE7, 0x3B, 0xC2, 0xDA, 0xFF, 0xF6, 0xCE, 0x3E, 0x76,
    0xE8, 0x36, 0x8C, 0x39, 0xD8, 0xF3, 0xE9, 0xA6, 0x42, 0xE6, 0xC1, 0x4C, 0x05, 0xBE, 0x17, 0xF2,
    0x5C, 0x1B, 0x19, 0xDB, 0x0F, 0xF3, 0xF8, 0x49, 0xEB, 0x36, 0xF6, 0x40, 0x6F, 0xAD, 0xC1, 0x8C
};
    //seed tables for AR v3
    uint8_t v3_deadtable1[256] = {
    0xD0, 0xFF, 0xBA, 0xE5, 0xC1, 0xC7, 0xDB, 0x5B, 0x16, 0xE3, 0x6E, 0x26, 0x62, 0x31, 0x2E, 0x2A,
    0xD1, 0xBB, 0x4A, 0xE6, 0xAE, 0x2F, 0x0A, 0x90, 0x29, 0x90, 0xB6, 0x67, 0x58, 0x2A, 0xB4, 0x45,
    0x7B, 0xCB, 0xF0, 0x73, 0x84, 0x30, 0x81, 0xC2, 0xD7, 0xBE, 0x89, 0xD7, 0x4E, 0x73, 0x5C, 0xC7,
    0x80, 0x1B, 0xE5, 0xE4, 0x43, 0xC7, 0x46, 0xD6, 0x6F, 0x7B, 0xBF, 0xED, 0xE5, 0x27, 0xD1, 0xB5,
    0xD0, 0xD8, 0xA3, 0xCB, 0x2B, 0x30, 0xA4, 0xF0, 0x84, 0x14, 0x72, 0x5C, 0xFF, 0xA4, 0xFB, 0x54,
    0x9D, 0x70, 0xE2, 0xFF, 0xBE, 0xE8, 0x24, 0x76, 0xE5, 0x15, 0xFB, 0x1A, 0xBC, 0x87, 0x02, 0x2A,
    0x58, 0x8F, 0x9A, 0x95, 0xBD, 0xAE, 0x8D, 0x0C, 0xA5, 0x4C, 0xF2, 0x5C, 0x7D, 0xAD, 0x51, 0xFB,
    0xB1, 0x22, 0x07, 0xE0, 0x29, 0x7C, 0xEB, 0x98, 0x14, 0xC6, 0x31, 0x97, 0xE4, 0x34, 0x8F, 0xCC,
    0x99, 0x56, 0x9F, 0x78, 0x43, 0x91, 0x85, 0x3F, 0xC2, 0xD0, 0xD1, 0x80, 0xD1, 0x77, 0xA7, 0xE2,
    0x43, 0x99, 0x1D, 0x2F, 0x8B, 0x6A, 0xE4, 0x66, 0x82, 0xF7, 0x2B, 0x0B, 0x65, 0x14, 0xC0, 0xC2,
    0x1D, 0x96, 0x78, 0x1C, 0xC4, 0xC3, 0xD2, 0xB1, 0x64, 0x07, 0xD7, 0x6F, 0x02, 0xE9, 0x44, 0x31,
    0xDB, 0x3C, 0xEB, 0x93, 0xED, 0x9A, 0x57, 0x05, 0xB9, 0x0E, 0xAF, 0x1F, 0x48, 0x11, 0xDC, 0x35,
    0x6C, 0xB8, 0xEE, 0x2A, 0x48, 0x2B, 0xBC, 0x89, 0x12, 0x59, 0xCB, 0xD1, 0x18, 0xEA, 0x72, 0x11,
    0x01, 0x75, 0x3B, 0xB5, 0x56, 0xF4, 0x8B, 0xA0, 0x41, 0x75, 0x86, 0x7B, 0x94, 0x12, 0x2D, 0x4C,
    0x0C, 0x22, 0xC9, 0x4A, 0xD8, 0xB1, 0x8D, 0xF0, 0x55, 0x2E, 0x77, 0x50, 0x1C, 0x64, 0x77, 0xAA,
    0x3E, 0xAC, 0xD3, 0x3D, 0xCE, 0x60, 0xCA, 0x5D, 0xA0, 0x92, 0x78, 0xC6, 0x51, 0xFE, 0xF9, 0x30
};
    uint8_t v3_deadtable2[256] = {
    0xAA, 0xAF, 0xF0, 0x72, 0x90, 0xF7, 0x71, 0x27, 0x06, 0x11, 0xEB, 0x9C, 0x37, 0x12, 0x72, 0xAA,
    0x65, 0xBC, 0x0D, 0x4A, 0x76, 0xF6, 0x5C, 0xAA, 0xB0, 0x7A, 0x7D, 0x81, 0xC1, 0xCE, 0x2F, 0x9F,
    0x02, 0x75, 0x38, 0xC8, 0xFC, 0x66, 0x05, 0xC2, 0x2C, 0xBD, 0x91, 0xAD, 0x03, 0xB1, 0x88, 0x93,
    0x31, 0xC6, 0xAB, 0x40, 0x23, 0x43, 0x76, 0x54, 0xCA, 0xE7, 0x00, 0x96, 0x9F, 0xD8, 0x24, 0x8B,
    0xE4, 0xDC, 0xDE, 0x48, 0x2C, 0xCB, 0xF7, 0x84, 0x1D, 0x45, 0xE5, 0xF1, 0x75, 0xA0, 0xED, 0xCD,
    0x4B, 0x24, 0x8A, 0xB3, 0x98, 0x7B, 0x12, 0xB8, 0xF5, 0x63, 0x97, 0xB3, 0xA6, 0xA6, 0x0B, 0xDC,
    0xD8, 0x4C, 0xA8, 0x99, 0x27, 0x0F, 0x8F, 0x94, 0x63, 0x0F, 0xB0, 0x11, 0x94, 0xC7, 0xE9, 0x7F,
    0x3B, 0x40, 0x72, 0x4C, 0xDB, 0x84, 0x78, 0xFE, 0xB8, 0x56, 0x08, 0x80, 0xDF, 0x20, 0x2F, 0xB9,
    0x66, 0x2D, 0x60, 0x63, 0xF5, 0x18, 0x15, 0x1B, 0x86, 0x85, 0xB9, 0xB4, 0x68, 0x0E, 0xC6, 0xD1,
    0x8A, 0x81, 0x2B, 0xB3, 0xF6, 0x48, 0xF0, 0x4F, 0x9C, 0x28, 0x1C, 0xA4, 0x51, 0x2F, 0xD7, 0x4B,
    0x17, 0xE7, 0xCC, 0x50, 0x9F, 0xD0, 0xD1, 0x40, 0x0C, 0x0D, 0xCA, 0x83, 0xFA, 0x5E, 0xCA, 0xEC,
    0xBF, 0x4E, 0x7C, 0x8F, 0xF0, 0xAE, 0xC2, 0xD3, 0x28, 0x41, 0x9B, 0xC8, 0x04, 0xB9, 0x4A, 0xBA,
    0x72, 0xE2, 0xB5, 0x06, 0x2C, 0x1E, 0x0B, 0x2C, 0x7F, 0x11, 0xA9, 0x26, 0x51, 0x9D, 0x3F, 0xF8,
    0x62, 0x11, 0x2E, 0x89, 0xD2, 0x9D, 0x35, 0xB1, 0xE4, 0x0A, 0x4D, 0x93, 0x01, 0xA7, 0xD1, 0x2D,
    0x00, 0x87, 0xE2, 0x2D, 0xA4, 0xE9, 0x0A, 0x06, 0x66, 0xF8, 0x1F, 0x44, 0x75, 0xB5, 0x6B, 0x1C,
    0xFC, 0x31, 0x09, 0x48, 0xA3, 0xFF, 0x92, 0x12, 0x58, 0xE9, 0xFA, 0xAE, 0x4F, 0xE2, 0xB4, 0xCC
};

    // ---- state from gbaPrint.cpp
    bool agbPrintEnabled = false;
    bool agbPrintProtect = false;

    // ---- state from gbaMgbaLog.cpp
    char mgbaLogBuffer[0x100];  // kBufferSize in gbaMgbaLog.cpp
    bool mgbaLogEnabled = false;

    // ---- state from internal/gbaBios.cpp
    int16_t sineTable[256] = {
    (int16_t)0x0000u, (int16_t)0x0192u, (int16_t)0x0323u, (int16_t)0x04B5u, (int16_t)0x0645u, (int16_t)0x07D5u, (int16_t)0x0964u, (int16_t)0x0AF1u,
    (int16_t)0x0C7Cu, (int16_t)0x0E05u, (int16_t)0x0F8Cu, (int16_t)0x1111u, (int16_t)0x1294u, (int16_t)0x1413u, (int16_t)0x158Fu, (int16_t)0x1708u,
    (int16_t)0x187Du, (int16_t)0x19EFu, (int16_t)0x1B5Du, (int16_t)0x1CC6u, (int16_t)0x1E2Bu, (int16_t)0x1F8Bu, (int16_t)0x20E7u, (int16_t)0x223Du,
    (int16_t)0x238Eu, (int16_t)0x24DAu, (int16_t)0x261Fu, (int16_t)0x275Fu, (int16_t)0x2899u, (int16_t)0x29CDu, (int16_t)0x2AFAu, (int16_t)0x2C21u,
    (int16_t)0x2D41u, (int16_t)0x2E5Au, (int16_t)0x2F6Bu, (int16_t)0x3076u, (int16_t)0x3179u, (int16_t)0x3274u, (int16_t)0x3367u, (int16_t)0x3453u,
    (int16_t)0x3536u, (int16_t)0x3612u, (int16_t)0x36E5u, (int16_t)0x37AFu, (int16_t)0x3871u, (int16_t)0x392Au, (int16_t)0x39DAu, (int16_t)0x3A82u,
    (int16_t)0x3B20u, (int16_t)0x3BB6u, (int16_t)0x3C42u, (int16_t)0x3CC5u, (int16_t)0x3D3Eu, (int16_t)0x3DAEu, (int16_t)0x3E14u, (int16_t)0x3E71u,
    (int16_t)0x3EC5u, (int16_t)0x3F0Eu, (int16_t)0x3F4Eu, (int16_t)0x3F84u, (int16_t)0x3FB1u, (int16_t)0x3FD3u, (int16_t)0x3FECu, (int16_t)0x3FFBu,
    (int16_t)0x4000u, (int16_t)0x3FFBu, (int16_t)0x3FECu, (int16_t)0x3FD3u, (int16_t)0x3FB1u, (int16_t)0x3F84u, (int16_t)0x3F4Eu, (int16_t)0x3F0Eu,
    (int16_t)0x3EC5u, (int16_t)0x3E71u, (int16_t)0x3E14u, (int16_t)0x3DAEu, (int16_t)0x3D3Eu, (int16_t)0x3CC5u, (int16_t)0x3C42u, (int16_t)0x3BB6u,
    (int16_t)0x3B20u, (int16_t)0x3A82u, (int16_t)0x39DAu, (int16_t)0x392Au, (int16_t)0x3871u, (int16_t)0x37AFu, (int16_t)0x36E5u, (int16_t)0x3612u,
    (int16_t)0x3536u, (int16_t)0x3453u, (int16_t)0x3367u, (int16_t)0x3274u, (int16_t)0x3179u, (int16_t)0x3076u, (int16_t)0x2F6Bu, (int16_t)0x2E5Au,
    (int16_t)0x2D41u, (int16_t)0x2C21u, (int16_t)0x2AFAu, (int16_t)0x29CDu, (int16_t)0x2899u, (int16_t)0x275Fu, (int16_t)0x261Fu, (int16_t)0x24DAu,
    (int16_t)0x238Eu, (int16_t)0x223Du, (int16_t)0x20E7u, (int16_t)0x1F8Bu, (int16_t)0x1E2Bu, (int16_t)0x1CC6u, (int16_t)0x1B5Du, (int16_t)0x19EFu,
    (int16_t)0x187Du, (int16_t)0x1708u, (int16_t)0x158Fu, (int16_t)0x1413u, (int16_t)0x1294u, (int16_t)0x1111u, (int16_t)0x0F8Cu, (int16_t)0x0E05u,
    (int16_t)0x0C7Cu, (int16_t)0x0AF1u, (int16_t)0x0964u, (int16_t)0x07D5u, (int16_t)0x0645u, (int16_t)0x04B5u, (int16_t)0x0323u, (int16_t)0x0192u,
    (int16_t)0x0000u, (int16_t)0xFE6Eu, (int16_t)0xFCDDu, (int16_t)0xFB4Bu, (int16_t)0xF9BBu, (int16_t)0xF82Bu, (int16_t)0xF69Cu, (int16_t)0xF50Fu,
    (int16_t)0xF384u, (int16_t)0xF1FBu, (int16_t)0xF074u, (int16_t)0xEEEFu, (int16_t)0xED6Cu, (int16_t)0xEBEDu, (int16_t)0xEA71u, (int16_t)0xE8F8u,
    (int16_t)0xE783u, (int16_t)0xE611u, (int16_t)0xE4A3u, (int16_t)0xE33Au, (int16_t)0xE1D5u, (int16_t)0xE075u, (int16_t)0xDF19u, (int16_t)0xDDC3u,
    (int16_t)0xDC72u, (int16_t)0xDB26u, (int16_t)0xD9E1u, (int16_t)0xD8A1u, (int16_t)0xD767u, (int16_t)0xD633u, (int16_t)0xD506u, (int16_t)0xD3DFu,
    (int16_t)0xD2BFu, (int16_t)0xD1A6u, (int16_t)0xD095u, (int16_t)0xCF8Au, (int16_t)0xCE87u, (int16_t)0xCD8Cu, (int16_t)0xCC99u, (int16_t)0xCBADu,
    (int16_t)0xCACAu, (int16_t)0xC9EEu, (int16_t)0xC91Bu, (int16_t)0xC851u, (int16_t)0xC78Fu, (int16_t)0xC6D6u, (int16_t)0xC626u, (int16_t)0xC57Eu,
    (int16_t)0xC4E0u, (int16_t)0xC44Au, (int16_t)0xC3BEu, (int16_t)0xC33Bu, (int16_t)0xC2C2u, (int16_t)0xC252u, (int16_t)0xC1ECu, (int16_t)0xC18Fu,
    (int16_t)0xC13Bu, (int16_t)0xC0F2u, (int16_t)0xC0B2u, (int16_t)0xC07Cu, (int16_t)0xC04Fu, (int16_t)0xC02Du, (int16_t)0xC014u, (int16_t)0xC005u,
    (int16_t)0xC000u, (int16_t)0xC005u, (int16_t)0xC014u, (int16_t)0xC02Du, (int16_t)0xC04Fu, (int16_t)0xC07Cu, (int16_t)0xC0B2u, (int16_t)0xC0F2u,
    (int16_t)0xC13Bu, (int16_t)0xC18Fu, (int16_t)0xC1ECu, (int16_t)0xC252u, (int16_t)0xC2C2u, (int16_t)0xC33Bu, (int16_t)0xC3BEu, (int16_t)0xC44Au,
    (int16_t)0xC4E0u, (int16_t)0xC57Eu, (int16_t)0xC626u, (int16_t)0xC6D6u, (int16_t)0xC78Fu, (int16_t)0xC851u, (int16_t)0xC91Bu, (int16_t)0xC9EEu,
    (int16_t)0xCACAu, (int16_t)0xCBADu, (int16_t)0xCC99u, (int16_t)0xCD8Cu, (int16_t)0xCE87u, (int16_t)0xCF8Au, (int16_t)0xD095u, (int16_t)0xD1A6u,
    (int16_t)0xD2BFu, (int16_t)0xD3DFu, (int16_t)0xD506u, (int16_t)0xD633u, (int16_t)0xD767u, (int16_t)0xD8A1u, (int16_t)0xD9E1u, (int16_t)0xDB26u,
    (int16_t)0xDC72u, (int16_t)0xDDC3u, (int16_t)0xDF19u, (int16_t)0xE075u, (int16_t)0xE1D5u, (int16_t)0xE33Au, (int16_t)0xE4A3u, (int16_t)0xE611u,
    (int16_t)0xE783u, (int16_t)0xE8F8u, (int16_t)0xEA71u, (int16_t)0xEBEDu, (int16_t)0xED6Cu, (int16_t)0xEEEFu, (int16_t)0xF074u, (int16_t)0xF1FBu,
    (int16_t)0xF384u, (int16_t)0xF50Fu, (int16_t)0xF69Cu, (int16_t)0xF82Bu, (int16_t)0xF9BBu, (int16_t)0xFB4Bu, (int16_t)0xFCDDu, (int16_t)0xFE6Eu
};
    uint32_t const base1 = 0x040000C0;
    uint32_t const base2 = 0x04000080;

    // ---- state from internal/gbaEreader.cpp
    char US_Ereader[19] = "CARDE READERPSAE01";
    char JAP_Ereader[19] = "CARDE READERPEAJ01";
    char JAP_Ereader_plus[19] = "CARDEREADER+PSAJ01";
    char rom_info[19];
    char Signature[0x29] = "E-Reader Dotcode -Created- by CaitSith2";
    unsigned char ShortDotCodeHeader[0x30] = {
    0x00, 0x30, 0x01, 0x01,
    0x00, 0x01, 0x05, 0x10,
    0x00, 0x00, 0x10, 0x12, 

    0x00, 0x00, 

    0x02, 0x00, 

    0x00, 0x00, 

    0x10, 0x47, 0xEF, 

    0x19, 0x00, 0x00, 0x00, 0x08, 0x4E, 0x49,
    0x4E, 0x54, 0x45, 0x4E, 0x44, 0x4F, 0x00, 0x22,
    0x00, 0x09, 

    0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
    0x00, 
    0x57 
};
    unsigned char LongDotCodeHeader[0x30] = {
    0x00, 0x30, 0x01, 0x02,
    0x00, 0x01, 0x08, 0x10,
    0x00, 0x00, 0x10, 0x12, 

    0x00, 0x00, 

    0x01, 0x00, 

    0x00, 0x00, 
    0x10, 0x9A, 0x99, 

    0x19, 0x00, 0x00, 0x00, 0x08, 0x4E, 0x49,
    0x4E, 0x54, 0x45, 0x4E, 0x44, 0x4F, 0x00, 0x22,
    0x00, 0x09, 

    0x00, 0x00, 
    0x00, 0x00, 0x00, 0x00,
    0x00, 0x00,
    0x00, 
    0x57 
};
    unsigned char shortheader[0x18] = {
    0x00, 0x02, 0x00, 0x01, 0x40, 0x10, 0x00, 0x1C,
    0x10, 0x6F, 0x40, 0xDA, 0x39, 0x25, 0x8E, 0xE0,
    0x7B, 0xB5, 0x98, 0xB6, 0x5B, 0xCF, 0x7F, 0x72
};
    unsigned char longheader[0x18] = {
    0x00, 0x03, 0x00, 0x19, 0x40, 0x10, 0x00, 0x2C,
    0x0E, 0x88, 0xED, 0x82, 0x50, 0x67, 0xFB, 0xD1,
    0x43, 0xEE, 0x03, 0xC6, 0xC6, 0x2B, 0x2C, 0x93
};
    unsigned char dotcodeheader[0x48];
    unsigned char dotcodedata[0xB38];
    unsigned char dotcodetemp[0xB00];
    int dotcodepointer;
    int dotcodeinterleave;
    int decodestate;
    uint32_t GFpow;
    unsigned char * DotCodeData;
    char filebuffer[2048];
    int dotcodesize;

    // ---- state from CPULoop()
    bool speedup_throttle_set = false;
    bool current_volume_saved = false;
    float current_volume = 0;
    // Scratch lines for the mid-scanline background glitch splice.
    uint32_t backdropSnapshot[240];
    uint32_t prevLineRender[240];
    uint32_t line0Snapshot[240];
    uint32_t line1Snapshot[240];
    uint32_t line2Snapshot[240];
    uint32_t line3Snapshot[240];

    // ---- sound (gbaSound.cpp): the emulated sound hardware. The driver
    // and the settings (volume, muting, filtering, sample rate) are the
    // frontend's, in gbaSound.h; changes to them are applied at the end of
    // the frame.
    void apply_control();
    void soundEvent8(uint32_t address, uint8_t data);
    void apply_volume(bool apu_only = false);
    void write_SGCNT0_H(int data);
    void soundEvent16(uint32_t address, uint16_t data);
    // Notifies the sound hardware that a timer has overflowed.
    void soundTimerOverflow(int timer);
    // Reads NR52/SOUNDCNT_X (address 0x84) returning the current PSG
    // channel-ON status from the APU in bits 0-3 plus the master enable
    // bit in bit 7. Bits 4-6 read as 0. Use this instead of reading
    // g_ioMem[NR52] directly when implementing CPU reads of 0x04000084,
    // since those status bits are auto-updated by hardware as PSG
    // channels start/stop and are commonly polled by games.
    uint8_t soundReadNR52();
    void end_frame(blip_time_t time);
    void apply_filtering();
    // Runs the sound hardware to the end of the frame and hands its
    // samples to the driver.
    void psoundTickfn();
    void apply_muting();
    void reset_apu();
    // Resets the emulated sound hardware.
    void soundReset();
    void remake_stereo_buffer();
    // The sound timing a state from version 13 on also holds (see
    // CPUTimingState() in gba.cpp): each FIFO's split between its ring
    // and the word playing, which decides when the refill DMA is asked
    // for, and the sound clock. Written as soundTimingStateSize() bytes.
    size_t soundTimingStateSize();
    void soundTimingStateSave(uint8_t* out);
    void soundTimingStateLoad(const uint8_t* in);
#ifdef __LIBRETRO__
    void soundSaveGame(uint8_t*& out);
    void soundReadGame(const uint8_t*& in);
#else
    void soundSaveGame(gzFile out);
    void soundReadGameOld(gzFile in, int version);
    void soundReadGame(gzFile in, int version);
#endif
    void InitStateTables_gbaSound();

    Gba_Pcm_Fifo pcm[2];
    Gb_Apu* gb_apu = nullptr;
    Stereo_Buffer* stereo_buffer = nullptr;
    Blip_Synth<blip_best_quality, 1> pcm_synth[3]; // 32 kHz, 16 kHz, 8 kHz
    // Number of 16.8 MHz clocks between calls to psoundTickfn(), and the
    // count since the last call.
    int SOUND_CLOCK_TICKS = 280896; // ~1074 samples per frame
    int soundTicks = 280896;
    // The settings as last applied to this emulator's hardware.
    float soundFiltering_ = -1.0f;
    float soundVolume_ = -1.0f;
    int soundEnableFlag_ = -1;
    long soundSampleRate_ = 0;
    int dummy_state[16];
    GbaSoundState soundState;
    variable_desc old_gba_state[70];
    variable_desc old_gba_state2[5];
    variable_desc gba_state[34];

    // ---- the disassembler (gbaCpuArmDis.cpp) and ELF loading and debug
    // information (gbaElf.cpp)
    char* addHex(char* dest, int siz, uint32_t val);
    char* addStr(char* dest, const char* src);
    int disArm(uint32_t offset, char* dest, unsigned dest_sz, int flags);
    int disThumb(uint32_t offset, char* dest, unsigned dest_sz, int flags);
    void elfAddLine(LineInfo* l, uint32_t a, int file, int line, int* max);
    void elfAddType(Type* type, CompileUnit* unit, uint32_t offset);
    void elfBuildSectionTable();
    void elfCleanUp(Function*);
    void elfCleanUp(Object* o);
    void elfCleanUp(ELFAbbrev** abbrevs);
    void elfCleanUp(Type* t);
    void elfCleanUp(CompileUnit* comp);
    void elfCleanUp();
    bool elfCopyProgramData(uint8_t* destination,
    unsigned capacity,
    unsigned base_address,
    unsigned address,
    const char* source,
    unsigned data_size);
    uint32_t elfDecodeLocation(Function* f, ELFBlock* o, LocationType* type, uint32_t base);
    uint32_t elfDecodeLocation(Function* f, ELFBlock* o, LocationType* type);
    void elfExecuteCFAInstructions(ELFFrameState* state, uint8_t* data, uint32_t len,
    uint32_t pc);
    int elfFindLine(CompileUnit* unit, Function* , uint32_t addr, const char** f);
    bool elfFindLineInModule(uint32_t* addr, const char* name, int line);
    bool elfFindLineInUnit(uint32_t* addr, CompileUnit* unit, int line);
    ELFAbbrev* elfGetAbbrev(ELFAbbrev** table, uint32_t number);
    const char* elfGetAddressSymbol(uint32_t addr);
    CompileUnit* elfGetCompileUnit(uint32_t addr);
    CompileUnit* elfGetCompileUnitForData(uint8_t* data);
    bool elfGetCurrentFunction(uint32_t addr, Function** f, CompileUnit** u);
    ELFfde* elfGetFde(uint32_t address);
    ELFFrameState* elfGetFrameState(ELFfde* fde, uint32_t address);
    void elfGetFunctionAttributes(CompileUnit* unit, uint32_t offset, Function* func);
    bool elfGetObject(const char* name, Function* f, CompileUnit* u, Object** o);
    void elfGetObjectAttributes(CompileUnit* unit, uint32_t offset, Object* o);
    ElfSection* elfGetSectionByName(const char* name);
    ElfSection* elfGetSectionByNumber(int number);
    const char* elfGetSymbol(int i, uint32_t* value, uint32_t* size, int* type);
    bool elfGetSymbolAddress(const char* sym, uint32_t* addr, uint32_t* size, int* type);
    void elfParseAranges();
    uint8_t* elfParseBlock(uint8_t* data, ELFAbbrev* abbrev, CompileUnit* unit,
    Function* func, Object** lastVar);
    void elfParseCFA();
    CompileUnit* elfParseCompUnit(uint8_t* data, uint8_t* abbrevData);
    uint8_t* elfParseCompileUnitChildren(uint8_t* data, CompileUnit* unit);
    uint8_t* elfParseFunction(uint8_t* data, ELFAbbrev* abbrev, CompileUnit* unit,
    Function** function);
    void elfParseLineInfo(CompileUnit* unit);
    uint8_t* elfParseObject(uint8_t* data, ELFAbbrev* abbrev, CompileUnit* unit,
    Object** object);
    Type* elfParseType(CompileUnit* unit, uint32_t);
    void elfParseType(uint8_t* data, uint32_t offset, ELFAbbrev* abbrev, CompileUnit* unit,
    Type** type);
    uint8_t* elfParseUnknownData(uint8_t* data, ELFAbbrev* abbrev, ELFAbbrev** abbrevs);
    void elfPatchGbaCartridgeHeader();
    void elfPrintCallChain(uint32_t address);
    bool elfRead(const char* name, int& siz, FILE* f);
    uint16_t elfRead2Bytes(uint8_t*);
    uint32_t elfRead4Bytes(uint8_t*);
    ELFAbbrev** elfReadAbbrevs(uint8_t* data, uint32_t offset);
    uint8_t* elfReadAttribute(uint8_t* data, ELFAttr* attr);
    uint32_t elfReadLEB128(uint8_t* data, int* bytesRead);
    bool elfReadProgram(int& size, bool parseDebug);
    uint8_t* elfReadSection(ElfSection* sh);
    int32_t elfReadSignedLEB128(uint8_t* data, int* bytesRead);
    char* elfReadString(uint8_t* data, int* bytesRead);
    void elfReadSymtab();
    uint8_t* elfSkipData(uint8_t* data, ELFAbbrev* abbrev, ELFAbbrev** abbrevs);

    // ---- state from src/core/gba/gbaElf.cpp
    Symbol * elfSymbols = NULL;
    char * elfSymbolsStrTab = NULL;
    int elfSymbolsCount = 0;
    std::unique_ptr<ELFIO::elfio, ElfReaderDeleter> g_elfReader;
    std::vector<ElfSection> g_elfSections;
    // All ELF container state now lives in g_elfReader / g_elfSections. No more
    // raw file-buffer globals — the legacy elfSectionHeaders[] / elfFileData were
    // never read outside this file.
    CompileUnit * elfCompileUnits = NULL;
    DebugInfo * elfDebugInfo = NULL;
    char * elfDebugStrings = NULL;
    ELFcie * elfCies = NULL;
    ELFfde ** elfFdes = NULL;
    int elfFdeCount = 0;
    // What elfGetAddressSymbol() returns.
    char elfAddressSymbolBuffer[256];
    CompileUnit * elfCurrentUnit = NULL;
};

#endif  // VBAM_CORE_GBA_GBA_H_
