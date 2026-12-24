#ifndef VBAM_CORE_GB_GB_H_
#define VBAM_CORE_GB_GB_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#if !defined(__LIBRETRO__)
#include <zlib.h>
#else
// zlib's, for the members that are not built for libretro.
typedef struct gzFile_s* gzFile;
#endif

#include "core/apu/Gb_Apu.h"
#include "core/base/file_util.h"
#include "core/base/system.h"
#include "core/gb/gbCartData.h"
#include "core/gb/gbCheats.h"
#include "core/gb/gbMemory.h"
#include "core/gb/gbSound.h"

class Simple_Effects_Buffer;

const int GB_C_FLAG = 0x10;
const int GB_H_FLAG = 0x20;
const int GB_N_FLAG = 0x40;
const int GB_Z_FLAG = 0x80;

typedef union {
    struct {
#ifdef WORDS_BIGENDIAN
        uint8_t B1, B0;
#else
        uint8_t B0, B1;
#endif
    } B;
    uint16_t W;
} gbRegister;

bool gbIsGameboyRom(const char*);

class GB;

// Each byte's bits in reverse order.
extern const uint8_t gbInvertTab[256];

// The user's Game Boy settings, which the frontend sets and every GB object
// reads.
extern int gbFrameSkip;
// Which console to be: automatic, Game Boy Color, Super Game Boy, Game Boy,
// Game Boy Advance, Super Game Boy 2.
extern uint32_t gbEmulatorType;
extern uint32_t gbPaletteOption;
extern bool gbBorderAutomatic;
// Bound to kPrefBorderOn: writing it writes the saved config.
extern bool gbBorderOn;
// The sound effects.
extern gb_effects_config_t gb_effects_config;

// This structure is used to save and restore the battery-backed RAM. It is
// similar to the iovec structure used in Linux.
struct VBamIoVec {
    // Pointer to the raw data.
    void* data;
    // Data length.
    size_t length;
    // Optional leeway for compatibility with older versions.
    int leeway = 0;
    // Optional action to take on read failure.
    // If this is set, `g_gbBatteryError` will not be set. A plain function
    // rather than a pointer to member: GB is not complete here, and MSVC
    // then warns that the member pointer's size depends on it (C4121).
    void (*action_on_failure)(GB&) = nullptr;
};

// The Game Boy printer's buffers.
constexpr int kGbPrinterMaxPacketDataSize = 0x280;
constexpr int kGbPrinterDataCapacity = kGbPrinterMaxPacketDataSize * 9;
constexpr int kGbPrinterPacketCapacity = 0x400;

// The Game Boy, Game Boy Color and Super Game Boy. All of a console's state
// is in its object: several can run at once, each in a thread if wanted.
class GB final : public Emulator {
public:
    explicit GB(EmulatorHost* host = nullptr);
    ~GB() override;

    void emuMain(int ticks) override { gbEmulate(ticks); }
    void emuReset() override { gbReset(); }
    void emuCleanUp() override { gbCleanUp(); }
#ifdef __LIBRETRO__
    bool emuReadState(const uint8_t* data) override { return gbReadSaveState(data); }
    unsigned emuWriteState(uint8_t* data) override { return gbWriteSaveState(data); }
#else
    bool emuReadBattery(const char* file) override { return ReadBatteryFile(file); }
    bool emuWriteBattery(const char* file) override { return WriteBatteryFile(file); }
    bool emuReadState(const char* file) override { return gbReadSaveState(file); }
    bool emuWriteState(const char* file) override { return gbWriteSaveState(file); }
    bool emuReadMemState(char* data, int size) override { return gbReadMemSaveState(data, size); }
    bool emuWriteMemState(char* data, int available, long& reserved) override {
        return gbWriteMemSaveState(data, available, reserved);
    }
    bool emuSnapshot(std::vector<uint8_t>& out) override;
    bool emuRestore(const std::vector<uint8_t>& snapshot) override;
    bool emuWritePNG(const char* file) override { return gbWritePNGFile(file); }
    bool emuWriteBMP(const char* file) override { return gbWriteBMPFile(file); }
#endif

    // Fill in the save state tables (where each field is, in this object).
    void InitStateTables_gb();
    void InitStateTables_gbSGB();
    void InitStateTables_gbSound();

    // A utilLoad() check: whether the file looks like a Game Boy boot ROM.
    static bool CPUIsGBBios(const char* file);
    bool ReadBatteryFile(const char* file_name);
    void ResetHuc3RTC();
    void ResetMBC3RTC();
    void ResetTama5RTC();
    bool WriteBatteryFile(const char* file_name);
    char* addHex(char* p, uint8_t value);
    char* addHex16(char* p, uint16_t value);
    char* addStr(char* p, const char* s);
    bool allowColorizerHack(void);
    void apply_effects();
    void apply_volume();
    void end_frame(blip_time_t time);
    bool gbAddGgCheat(const char* code, const char* desc);
    bool gbAddGsCheat(const char* code, const char* desc);
    // Attempts to apply `patchName` to the currently loaded ROM. Returns true on
    // success.
    bool gbApplyPatch(const char* patchName);
    // Rebuilds the CGB banked entries of gbMemoryMap from register_VBK and
    // register_SVBK, masking them to the bit widths the hardware registers have.
    // Called after loading a save state, where those values arrive unvalidated.
    // Exposed so the save state tests can drive it without a ROM.
    void gbApplySaveStateBanks();
    void gbApplyTimingState(const std::vector<uint8_t>& in);
    bool gbBorderVisible();
    void gbCPUInit(const char* biosFileName, bool useBiosFile);
    bool gbCgbPaletteAccessValid(void);
    bool gbCgbRegsUnlocked(void);
    void gbCheatDisable(int i);
    void gbCheatEnable(int i);
    uint8_t gbCheatRead(uint16_t address);
    bool gbCheatReadGSCodeFile(const char* fileName);
    void gbCheatRemove(int i);
    void gbCheatRemoveAll();
    void gbCheatUpdateMap();
    void gbCheatWrite(bool reboot);
    bool gbCheatsLoadCheatList(const char* file);
    void gbCheatsReadGame(gzFile gzFile, int version);
    void gbCheatsReadGameSkip(gzFile gzFile, int version);
    void gbCheatsSaveCheatList(const char* file);
    void gbCheatsSaveGame(gzFile gzFile);
    int gbClampCheatCount(int count);
    void gbCleanUp();
    void gbCompareLYToLYC();
    void gbCopyCheatText(char* dest, size_t dest_size, const char* src);
    void gbCopyMemory(uint16_t d, uint16_t s, int count);
    int gbDis(char* buffer, int buflen, uint16_t address);
    int gbDmaBusClass(uint16_t addr);
    void gbDoHdma();
    void gbDrawLine();
    void gbDrawSpriteTile(int tile, int x, int y, int t, int flags,
    int size, int spriteNumber);
    void gbDrawSprites(bool draw);
    void gbEmulate(int ticksToStop);
    // A frame, whatever the link (LinkRollbackFrame()).
    void gbEmulateFrame(int ticksToStop);
    // The game's battery save, as the battery file holds it (the cartridge's RAM,
    // then its clock). Empty without a battery. gbSetBattery() returns false, and
    // changes nothing, if the save does not fit the game.
    std::vector<uint8_t> gbGetBattery();
    void gbGetHardwareType();
    int gbGetNextEvent(int _clockTicks);
    bool gbInitializeRom(size_t romSize);
    bool gbIsMBC1Multicart();
    void gbJoypad_interrupt();
    bool gbLcdOnGlitchActive(void);
    void gbLcd_interrupt();
    // Attempts to load the ROM file at `filename`. Returns true on success.
    bool gbLoadRom(const char* filename);
    // Attempts to load the ROM at `romData`, with a size of `romSize`. This will
    // make a copy of `romData`. Returns true on success.
    bool gbLoadRomData(const char* data, size_t size);
    void gbOamBugAccess(uint16_t addr, int type, int cyclesBeforeEnd);
    void gbOamBugCorrupt(int type, int row);
    uint16_t gbOamBugReadWord(int offset);
    void gbOamBugWriteWord(int offset, uint16_t value);
    bool gbOamDmaBlocked(void);
    bool gbOamDmaBusActive(void);
    bool gbOamDmaConflictRead(uint16_t address, uint8_t* out);
    bool gbOamDmaConflictWrite(uint16_t address, uint8_t value);
    void gbOamDmaFlushForPpu(void);
    void gbOamDmaFlushIfDue(void);
    int gbOamDmaInflightIndex(void);
    bool gbPrinterCheckCRC();
    void gbPrinterCommand();
    void gbPrinterReceiveData();
    void gbPrinterReset();
    uint8_t gbPrinterSend(uint8_t b);
    void gbPrinterShowData();
    bool gbReadGSASnapshot(const char* fileName);
    bool gbReadMemSaveState(char* memory, int available);
    // Forward declaration — gbReadMemory is defined further down.
    uint8_t gbReadMemory(uint16_t address);
    uint8_t gbReadMemoryAt(uint16_t address, int endOff);
    bool gbReadSaveState(gzFile gzFile);
    bool gbReadSaveState(const char* name);
    bool gbReadSaveState(const uint8_t* data);
    void gbRenderLine();
    void gbReset();
    // Resets gbPalette to systemGbPalette and gbPaletteOption value. This is called
    // in gbReset and only needs to be called when systemGbPalette or
    // gbPaletteOption is updated while a GB game is running.
    void gbResetPalette();
    void gbSelectColorizationPalette();
    void gbSerialMasterEdge(void);
    void gbSerial_interrupt();
    bool gbSetBattery(const std::vector<uint8_t>& battery);
    void gbSgbAttributeBlock();
    void gbSgbAttributeCharacter();
    void gbSgbAttributeDivide();
    void gbSgbAttributeLine();
    void gbSgbChrTransfer();
    void gbSgbCommand();
    void gbSgbDoBitTransfer(uint8_t value);
    void gbSgbDraw16Bit(uint16_t* p, uint16_t v);
    void gbSgbDraw24Bit(uint8_t* p, uint16_t v);
    void gbSgbDraw32Bit(uint32_t* p, uint16_t v);
    void gbSgbDraw8Bit(uint8_t* p, uint16_t v);
    void gbSgbDrawBorderTile(int x, int y, int tile, int attr);
    void gbSgbFillScreen(uint16_t color);
    // !defined(__LIBRETRO__)
    void gbSgbInit();
    void gbSgbMaskEnable();
    void gbSgbMultiRequest();
    void gbSgbPicture();
    void gbSgbReadGame(const uint8_t*& data);
    void gbSgbReadGame(gzFile gzFile, int version);
    void gbSgbRenderBorder();
    void gbSgbRenderScreenToBuffer();
    void gbSgbReset();
    // Abandons the packet in progress but keeps the position in a multi-packet
    // command; safe to call whenever the receiver should give up on the current
    // packet without discarding the ones already accepted.
    void gbSgbResetPacketState();
    // Abandons the whole command, position included. For a receiver that cannot
    // resume what it was doing -- a boot ROM handover, or an index past the end of
    // the packet buffer.
    void gbSgbResetPacketStateFull();
    void gbSgbSaveGame(uint8_t*& data);
    void gbSgbSaveGame(gzFile gzFile);
    void gbSgbScpPalette();
    void gbSgbSetATF(int n);
    void gbSgbSetATFList();
    void gbSgbSetColumnPalette(uint8_t col, uint8_t p);
    void gbSgbSetPalette(int a, int b, uint16_t* p);
    void gbSgbSetPalette();
    void gbSgbSetRowPalette(uint8_t row, uint8_t p);
    void gbSgbShutdown();
    int gbSoundAccessTime(void);
    // Changes effects configuration
    void gbSoundConfigEffects(gb_effects_config_t const& c);
    // Divider reset (DIV write / speed switch): frame-sequencer edge glitch.
    void gbSoundDivReset(int st, bool tap_high);
    // Emulates write to sound hardware
    void gbSoundEvent(int st, uint16_t address, uint8_t data);
    // Boot alignment of the APU frame sequencer to the divider.
    void gbSoundFrameSeqAlign(int st, int to_next_st, int phase);
    bool gbSoundGetDeclicking();
    // Emulates read from sound hardware
    uint8_t gbSoundRead(int st, uint16_t address);
    void gbSoundReadGame(int version, gzFile in);
    void gbSoundReadGame(const uint8_t*& in);
    void gbSoundReadGameOld(int version, gzFile gzFile);
    // Resets emulated sound hardware
    void gbSoundReset();
    void gbSoundSaveGame(gzFile out);
    void gbSoundSaveGame(uint8_t*& out);
    // Manages declicking mode. When enabled, clicks are reduced. Note that clicks
    // are normal for GB and GBC sound hardware.
    void gbSoundSetDeclicking(bool enable);
    //// GB sound options
    void gbSoundSetSampleRate(long sampleRate);
    // Notifies emulator that SOUND_CLOCK_TICKS clocks have passed
    void gbSoundTick(int st);
    void gbSpeedSwitch();
    void gbTimer_interrupt();
    std::vector<uint8_t> gbTimingState();
    void gbTraceStatRaise(const char* src, int fired);
    // Forward declarations for trace state defined above gbReadMemory.
    void gbTraceStatRead(uint8_t statv);
    long long gbTraceStatThresh(void);
    void gbUpdateJoypads();
    void gbVblank_interrupt();
    bool gbVerifyGgCode(const char* code);
    bool gbVerifyGsCode(const char* code);
    bool gbVramReadAccessValid(void);
    bool gbVramWriteAccessValid(void);
    bool gbWriteBMPFile(const char* fileName);
    bool gbWriteMemSaveState(char* memory, int available, long& reserved);
    void gbWriteMemory(uint16_t address, uint8_t value);
    void gbWriteMemoryAt(uint16_t address, uint8_t value, int endOff);
    bool gbWritePNGFile(const char* fileName);
    bool gbWriteSaveState(gzFile gzFile);
    bool gbWriteSaveState(const char* name);
    unsigned int gbWriteSaveState(uint8_t* data);
    void gb_remake_stereo_buffer();
    void mapperGGROM(uint16_t address, uint8_t value);
    void mapperGS3ROM(uint16_t address, uint8_t value);
    void mapperHuC1RAM(uint16_t address, uint8_t value);
    void mapperHuC1ROM(uint16_t address, uint8_t value);
    void mapperHuC3RAM(uint16_t address, uint8_t value);
    void mapperHuC3ROM(uint16_t address, uint8_t value);
    uint8_t mapperHuC3ReadRAM(uint16_t address);
    void mapperMBC1RAM(uint16_t address, uint8_t value);
    void mapperMBC1ROM(uint16_t address, uint8_t value);
    uint8_t mapperMBC1ReadRAM(uint16_t address);
    void mapperMBC2RAM(uint16_t address, uint8_t value);
    void mapperMBC2ROM(uint16_t address, uint8_t value);
    uint8_t mapperMBC2ReadRAM(uint16_t address);
    void mapperMBC3RAM(uint16_t address, uint8_t value);
    void mapperMBC3ROM(uint16_t address, uint8_t value);
    uint8_t mapperMBC3ReadRAM(uint16_t address);
    void mapperMBC5RAM(uint16_t address, uint8_t value);
    void mapperMBC5ROM(uint16_t address, uint8_t value);
    uint8_t mapperMBC5ReadRAM(uint16_t address);
    void mapperMBC7RAM(uint16_t address, uint8_t value);
    void mapperMBC7ROM(uint16_t address, uint8_t value);
    uint8_t mapperMBC7ReadRAM(uint16_t address);
    void mapperMMM01RAM(uint16_t address, uint8_t value);
    void mapperMMM01ROM(uint16_t address, uint8_t value);
    void mapperTAMA5RAM(uint16_t address, uint8_t value);
    uint8_t mapperTAMA5ReadRAM(uint16_t address);
    void memoryUpdateHuC3Clock();
    void memoryUpdateHuC3Latch();
    void memoryUpdateMBC1Mapping();
    void memoryUpdateMBC3Clock();
    void memoryUpdateMapGS3();
    void memoryUpdateMapHuC1();
    void memoryUpdateMapHuC3();
    void memoryUpdateMapMBC1();
    void memoryUpdateMapMBC2();
    void memoryUpdateMapMBC3();
    void memoryUpdateMapMBC5();
    void memoryUpdateMapMBC7();
    void memoryUpdateMapMMM01();
    void memoryUpdateMapTAMA5();
    void memoryUpdateTAMA5Clock();
    void reset_apu();
    // Allows invalid vram/palette access needed for Colorizer hacked games in GBC/GBA hardware
    void setColorizerHack(bool value);

    // ---- state from gb.cpp
    // Mapper functions.
    void (GB::*g_mapper)(uint16_t, uint8_t) = nullptr;
    void (GB::*g_mapperRAM)(uint16_t, uint8_t) = nullptr;
    uint8_t (GB::*g_mapperReadRAM)(uint16_t) = nullptr;
    void (GB::*g_mapperUpdateClock)() = nullptr;
    // Set to true on battery load error.
    bool g_gbBatteryError = false;
    std::vector<VBamIoVec> g_vbamIoVecs;
    // debugging
    bool memorydebug = false;
    // Set once the CGB+SGB handover has captured the border. Prevents
    // gbGetHardwareType from re-enabling gbSgbMode on subsequent resets in the
    // same session. Cleared on ROM load in gbCPUInit.
    bool gbSgbBorderCaptured = false;
    // Set for one gbReset only, and cleared as that reset consumes it. The SGB
    // border handover resets the machine to restart the cart in CGB mode; with a
    // boot ROM in use that would run the boot animation a second time, so the
    // player sees the logo scroll once before the border arrives and again after.
    // The reset is still needed -- only the boot ROM replay is not.
    bool gbSkipBiosNextReset = false;
    bool inBios = false;
    // registers
    gbRegister PC;
    gbRegister SP;
    gbRegister AF;
    gbRegister BC;
    gbRegister DE;
    gbRegister HL;
    uint16_t IFF = 0;
    // 0xff04
    uint8_t register_DIV = 0;
    // 0xff05
    uint8_t register_TIMA = 0;
    // 0xff06
    uint8_t register_TMA = 0;
    // 0xff07
    uint8_t register_TAC = 0;
    // 0xff0f
    uint8_t register_IF = 0;
    // 0xff40
    uint8_t register_LCDC = 0;
    // 0xff41
    uint8_t register_STAT = 0;
    // 0xff42
    uint8_t register_SCY = 0;
    // 0xff43
    uint8_t register_SCX = 0;
    // 0xff44
    uint8_t register_LY = 0;
    // 0xff45
    uint8_t register_LYC = 0;
    // 0xff46
    uint8_t register_DMA = 0;
    // 0xff4a
    uint8_t register_WY = 0;
    // 0xff4b
    uint8_t register_WX = 0;
    // 0xff4f
    uint8_t register_VBK = 0;
    // 0xff51
    uint8_t register_HDMA1 = 0;
    // 0xff52
    uint8_t register_HDMA2 = 0;
    // 0xff53
    uint8_t register_HDMA3 = 0;
    // 0xff54
    uint8_t register_HDMA4 = 0;
    // 0xff55
    uint8_t register_HDMA5 = 0;
    // 0xff70
    uint8_t register_SVBK = 0;
    // 0xffff
    uint8_t register_IE = 0;
    // ticks definition
    int GBDIV_CLOCK_TICKS = 64;
    int GBLCD_MODE_0_CLOCK_TICKS = 51;
    int GBLCD_MODE_1_CLOCK_TICKS = 1140;
    int GBLCD_MODE_2_CLOCK_TICKS = 20;
    int GBLCD_MODE_3_CLOCK_TICKS = 43;
    int GBLY_INCREMENT_CLOCK_TICKS = 114;
    int GBTIMER_MODE_0_CLOCK_TICKS = 256;
    int GBTIMER_MODE_1_CLOCK_TICKS = 4;
    int GBTIMER_MODE_2_CLOCK_TICKS = 16;
    int GBTIMER_MODE_3_CLOCK_TICKS = 64;
    int GBSERIAL_CLOCK_TICKS = 128;
    int GBSYNCHRONIZE_CLOCK_TICKS = 52920;
    // general
    gbCartData g_gbCartData;
    int clockTicks = 0;
    bool gbSystemMessage = false;
    int gbGBCColorType = 0;
    int gbHardware = 0;
    int gbRemainingClockTicks = 0;
    int gbOldClockTicks = 0;
    int gbIntBreak = 0;
    int gbInterruptLaunched = 0;
    // breakpoint
    bool breakpoint = false;
    // interrupt
    int gbInt48Signal = 0;
    int gbInterruptWait = 0;
    // Interrupt-dispatch state machine. The SM83 dispatch takes 5 M-cycles:
    // two internal cycles, the PC-high push, the PC-low push and the vector
    // jump. IE and IF are read twice — once to decide that an interrupt
    // fires at all, and again (between the two pushes) to pick the vector.
    // A higher-priority interrupt raised during the first dispatch cycles
    // therefore hijacks the dispatch (Pinball Deluxe), and a PC-high push
    // that lands on IE ($FFFF) can cancel it entirely, jumping to $0000
    // (mooneye interrupts/ie_push). The dispatch always completes within a
    // single gbEmulate() call, so this state never has to be serialized.
    int gbIrqDispatchStage = 0;
    uint8_t gbIrqDispatchArmed = 0;
    uint8_t gbIrqDispatchIE = 0;
    // Mode-3 fine-scroll penalty: SCX%8 shifts the BG fetcher, extending
    // mode 3 (and shortening H-Blank) by up to 7 T-cycles. Quantized to
    // this core's M-cycle ticks that is +1 tick for SCX%8 = 1-4 and +2
    // ticks for 5-7 (mooneye ppu/hblank_ly_scx_timing-GS: the STAT mode-0
    // interrupt to LY-increment distance is 51/50/49 cycles). Latched per
    // pipeline at each mode 2->3 transition so the mode 3 add and the
    // mode 0 subtract always balance to a full line even if the game
    // writes SCX mid-line.
    int gbScxMode3Extra = 0;
    int gbScxMode3ExtraDelayed = 0;
    // Global emulated M-cycle counter. Originally debug-only, now also the
    // time base for the TIMA reload window and the OAM DMA window.
    uint64_t gbCycleCounter = 0;
    // TIMA overflow-reload window (mooneye timer/tima_reload,
    // tima_write_reloading, tma_write_reloading): when TIMA overflows it
    // reads $00 for exactly one M-cycle before TMA is loaded. A TIMA write
    // in that window cancels the reload; a TIMA write on the reload cycle
    // itself is ignored; a TMA write on the reload cycle propagates into
    // TIMA. Cycle-stamped against gbCycleCounter.
    int gbTimaReloadPending = 0;
    uint64_t gbTimaReloadCycle = 0;
    uint64_t gbTimaReloadAppliedCycle = (uint64_t)-1;
    // Timed OAM DMA (mooneye oam_dma_timing/start/restart and every
    // instruction-timing test that uses OAM DMA as its probe): a write to
    // $FF46 at cycle W makes OAM unreadable (reads $FF) and unwritable for
    // access-completion cycles [W+2, W+162). The 160-byte copy itself is
    // performed immediately (the content is only observable once the
    // window closes). A restart during the setup delay extends the window.
    // gbMemAccessCycleAdj is the distance (in M-cycles) between the end of
    // the current instruction and the memory access being performed, set
    // via gbReadMemoryAt/gbWriteMemoryAt for opcodes whose accesses do not
    // happen in their final machine cycle. Opcode fetches complete one
    // cycle after instruction start (adj -1).
    uint64_t gbOamDmaBlockFrom = 0;
    uint64_t gbOamDmaBlockUntil = 0;
    int gbOamDmaCopyPending = 0;
    uint16_t gbOamDmaCopySource = 0;
    // The transfer reads its source as it runs, not when it completes. Games
    // commonly write their sprite table, start the transfer, then immediately
    // reuse that buffer to build the next frame; sampling the source at the end
    // of the window copies the rewritten buffer instead, and the sprites for that
    // frame come out wrong or missing.
    uint8_t gbOamDmaStaging[0xa0];
    int gbMemAccessCycleAdj = 0;
    // OAM DMA bus conflicts (gambatte oamdma/oamdma_src*_busy*): while the
    // DMA engine owns a bus, a CPU read from an address on that same bus
    // returns the byte the DMA is currently transferring, and a CPU write
    // replaces that in-flight byte (it lands in OAM) without reaching the
    // addressed memory. Buses: external (ROM, cart RAM — plus WRAM/echo on
    // DMG, where WRAM shares the external bus), video (VRAM); on CGB the
    // WRAM bus is separate. Transfer byte i is on the bus during cycle
    // gbOamDmaTransferStart + i.
    uint64_t gbOamDmaTransferStart = 0;
    int gbOamDmaSrcBusClass = -1;
    uint8_t gbOamDmaOverride[0xa0];
    uint8_t gbOamDmaOverridden[0xa0];
    // Master-mode serial transfer with no link partner: the transfer
    // completes at the 8th edge of the free-running 8192 Hz serial clock,
    // which is derived from the same divider as DIV — edges align to the
    // reset time, not the SC write (mooneye serial/boot_sclk_align).
    int gbSerialMasterWait = 0;
    // A CGB speed switch (STOP with KEY1 armed) stalls the CPU for 0x20000
    // T-cycles; the peripherals keep running at the OLD speed and the
    // actual clock switch happens when the stall ends (gambatte
    // speedchange/speedchange*_tima*).
    int gbSpeedSwitchPending = 0;
    int gbSpeedSwitchDivCarry = 0;
    // Edge-stepped master transfer (gambatte serial/*): one bit shifts per
    // serial-clock falling edge — SB itself is only committed on reads (see
    // the $FF01 read handler) and at completion, so pipelined sends that
    // rewrite SB mid-transfer are not corrupted. The arriving byte is
    // gbSerialShiftIn (MSB first); the completion IRQ fires on the 8th
    // edge. gbSerialPeriodCycles is 128 (8192 Hz) or 4 (CGB fast clock).
    uint8_t gbSerialShiftIn = 0xff;
    int gbSerialEdgesLeft = 0;
    int gbSerialPeriodCycles = 128;
    // First line after LCD enable: the PPU skips the OAM scan and STAT
    // reads mode 0 until mode 3 begins (mooneye ppu/stat_lyc_onoff,
    // lcdon_timing-GS).
    int gbLcdOnGlitchMode0 = 0;
    // Debug bookkeeping for VBAM_TRACE_GBIRQ (no effect on emulation).
    uint64_t gbLastOamRaiseCycle = 0;
    uint64_t gbLastTimerRaiseCycle = 0;
    uint64_t gbLastRetiCycle = 0;
    uint64_t gbIrqDecisionCycle = 0;
    // VBAM_GB_TRACE
    // On DMG/SGB the OAM (mode 2) STAT interrupt for line 0 — the one at the
    // mode 1 -> mode 2 transition when V-Blank ends — is raised one M-cycle
    // after the mode transition itself (mooneye ppu/intr_1_2_timing-GS). The
    // immediate LCD pass decides whether the IRQ fires (STAT blocking is
    // evaluated there) and the delayed LCD pass, which runs exactly one tick
    // behind, sets the IF bit. Not serialized: the window is a single
    // M-cycle, so only a save state captured inside it could lose one IRQ.
    int gbVblankEndOamIrqPending = 0;
    // DMG-compatibility mode on CGB/AGB hardware: CGB CPU revision, but the
    // CGB-only control registers are locked (set in gbGetHardwareType).
    int gbCgbDmgCompat = 0;
    // serial
    int gbSerialOn = 0;
    int gbSerialTicks = 0;
    int gbSerialBits = 0;
    // timer
    int gbTimerOn = 0;
    int gbTimerTicks = GBTIMER_MODE_0_CLOCK_TICKS;
    int gbTimerClockTicks = GBTIMER_MODE_0_CLOCK_TICKS;
    int gbTimerMode = 0;
    bool gbIncreased = false;
    // The internal timer is always active, and it is
    // not reset by writing to register_TIMA/TMA, but by
    // writing to register_DIV...
    int gbInternalTimer = 0x55;
    bool gbTimerModeChange = false;
    bool gbTimerOnChange = false;
    // lcd
    bool gbScreenOn = true;
    int gbLcdMode = 2;
    int gbLcdModeDelayed = 2;
    int gbLcdTicks = GBLCD_MODE_2_CLOCK_TICKS - 1;
    int gbLcdTicksDelayed = GBLCD_MODE_2_CLOCK_TICKS;
    // VBAM_GB_TRACE
    int gbLcdLYIncrementTicks = 114;
    int gbLcdLYIncrementTicksDelayed = 115;
    int gbScreenTicks = 0;
    uint8_t gbSCYLine[300];
    // Per-pixel LCDC snapshot within the current line, for mid-scanline
    // tile map / tile data select changes (gambatte bgtilemap/bgtiledata).
    uint8_t gbLcdcLine[300];
    // gbSCXLine is used for the emulation (bug) of the SX change
    // found in the Artic Zone game.
    uint8_t gbSCXLine[300];
    // gbBgpLine is used for the emulation of the
    // Prehistorik Man's title screen scroller.
    uint8_t gbBgpLine[300];
    uint8_t gbObp0Line[300];
    uint8_t gbObp1Line[300];
    // gbSpritesTicks is used for the emulation of Parodius' Laser Beam.
    uint8_t gbSpritesTicks[300];
    // gbOAMLatch is a copy of OAM taken at mode 2 entry each scanline.
    // Real GBC hardware locks OAM during modes 2 and 3, so both pipeline
    // passes in gbDrawSprites must see the same OAM state.
    uint8_t gbOAMLatch[0xa0];
    uint8_t oldRegister_WY;
    bool gbLYChangeHappened = false;
    bool gbLCDChangeHappened = false;
    int gbLine99Ticks = 1;
    int gbRegisterLYLCDCOffOn = 0;
    int inUseRegister_WY = 0;
    // Used to keep track of the line that ellapse
    // when screen is off
    int gbWhiteScreen = 0;
    bool gbBlackScreen = false;
    int register_LCDCBusy = 0;
    // Internal timer state (gb.cpp). Exposed for the headless test
    // runner so it can patch DIV/internal-timer values to match the
    // boot-ROM exit state expected by Mooneye's boot_div tests.
    int gbDivTicks = GBDIV_CLOCK_TICKS;
    // cgb
    int gbVramBank = 0;
    int gbWramBank = 1;
    //sgb
    bool gbSgbResetFlag = false;
    // gbHdmaDestination is 0x99d0 on startup (tested on HW)
    // but I'm not sure what gbHdmaSource is...
    int gbHdmaSource = 0x99d0;
    int gbHdmaDestination = 0x99d0;
    int gbHdmaBytes = 0x0000;
    int gbHdmaOn = 0;
    int gbSpeed = 0;
    // frame counting
    int gbFrameCount = 0;
    int gbFrameSkipCount = 0;
    // timing
    uint32_t gbLastTime = 0;
    int gbSynchronizeTicks = GBSYNCHRONIZE_CLOCK_TICKS;
    // emulator features
    int gbCaptureNumber = 0;
    bool gbCapture = false;
    bool gbCapturePrevious = false;
    int gbJoymask[4] = { 0, 0, 0, 0 };
    bool allow_colorizer_hack;
    variable_desc gbSaveGameStruct[35];
    variable_desc gbSaveGameStruct2[8];
    variable_desc gbSaveGameStruct3[36];
    // The timing state a state from version 14 on also holds: the cycle
    // counter and what is stamped from it, the OAM DMA, the TIMA reload, the
    // IRQ dispatch, the serial shifter, the per-line latches, the rest of the
    // timing bookkeeping and the picture. Without it a loaded state ran
    // differently from the same game played straight through, which a link
    // that rolls back to correct a guess cannot have: the replay must be the
    // same game.
    variable_desc gbSaveGameTimingStruct[56];

    // gbEmulate()'s turbo button state.
    bool speedup_throttle_set = false;
    uint32_t last_throttle = 0;
    // Counts serial ticks, to transfer on every fifth.
    int gbSioCounter = 0;

    // ---- state from gbCheats.cpp
    gbCheat gbCheatList[MAX_CHEATS];
    int gbCheatNumber = 0;
    int gbNextCheat = 0;
    bool gbCheatMap[0x10000];

    uint16_t gbLineMix[160];
    uint16_t gbWindowColor[160];

    // gbDrawSprites()'s state from line to line.
    unsigned long long gbSpritesWindowMask = 0;
    int gbSpritesTotalT = 0;
    int gbSpritesPrevTicks = 0;

    // ---- state from gbGlobals.cpp
    uint8_t * gbMemoryMap[16];
    uint8_t * gbMemory = NULL;
    uint8_t * gbVram = NULL;
    uint8_t * gbRom = NULL;
    uint8_t * gbRam = NULL;
    uint8_t * gbWram = NULL;
    uint16_t * gbLineBuffer = NULL;
    uint8_t * gbTAMA5ram = NULL;
    uint16_t gbPalette[128];
    uint8_t gbBgp[4] = { 0, 1, 2, 3 };
    uint8_t gbObp0[4] = { 0, 1, 2, 3 };
    uint8_t gbObp1[4] = { 0, 1, 2, 3 };
    int gbWindowLine = -1;
    int gbBorderLineSkip = 160;
    int gbBorderRowSkip = 0;
    int gbBorderColumnSkip = 0;
    int gbDmaTicks = 0;
    uint8_t gbCartBus = 0xff;
    // Whether a border is on screen. Automatic mode sets this, not the setting.
    bool gbBorderShown = false;
    bool gbCgbMode = false;
    bool gbSgbMode = false;
    // The device on the serial port: the link or the printer. Empty for none.
    std::function<uint8_t(uint8_t)> gbSerialFunction;

    // ---- state from gbMemory.cpp
    uint8_t gbDaysinMonth[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    mapperMBC1 gbDataMBC1 = {
        0,
        1,
        0,
        0,
        0,
        0,
        0
    };
    mapperMBC2 gbDataMBC2 = {
        0,
        1
    };
    // The latch control last logged (mapperMBC3ReadRAM(), DEBUG builds).
    int mbc3PrevLControl = -1;
    mapperMBC3 gbDataMBC3 = {
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        {(time_t)-1}
    };
    mapperMBC5 gbDataMBC5 = {
        0,
        1,
        0,
        0,
        0,
        0
    };
    mapperMBC7 gbDataMBC7 = {
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
    };
    mapperHuC1 gbDataHuC1 = {
        0,
        1,
        0,
        0,
        0,
        0
    };
    mapperHuC3 gbDataHuC3 = {
        0,
        1,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
    };
    mapperHuC3RTC gbRTCHuC3 = {
        {0},
        0,
        0,
        0,
        0,
        { 0 }
    };
    // TAMA5 (for Tamagotchi 3 (gb)).
    // Very basic (and ugly :p) support, only rom bank switching is actually working...
    mapperTAMA5 gbDataTAMA5 = {
        1,
        1,
        0,
        0,
        0,
        0,
        0,
        {
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0
        },
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        0,
        {(time_t)-1}
    };
    // MMM01 Used in Momotarou collection (however the rom is corrupted)
    mapperMMM01 gbDataMMM01 = {
        0,
        1,
        0,
        0,
        0,
        0,
        0
    };
    // GS3 Used to emulate the GS V3.0 rom bank switching
    mapperGS3 gbDataGS3 = { 1 };

    // ---- state from gbPrinter.cpp
    uint8_t gbPrinterStatus = 0;
    int gbPrinterState = 0;
    uint8_t gbPrinterData[kGbPrinterDataCapacity];
    uint8_t gbPrinterPacket[kGbPrinterPacketCapacity];
    int gbPrinterCount = 0;
    int gbPrinterDataCount = 0;
    int gbPrinterDataSize = 0;
    uint8_t gbPrinterResult = 0;

    // ---- state from gbSGB.cpp
    uint8_t * gbSgbBorderChar = NULL;
    uint8_t * gbSgbBorder = NULL;
    int gbSgbCGBSupport = 0;
    // Set when gbSgbReadGame keeps the on-screen border rather than the state's.
    // The colours in gbPalette[64..127] have to be held back with the tiles.
    bool gbSgbKeptExistingBorder = false;
    // The colour to draw the border's transparent pixels in, taken when the border
    // arrives. Border tiles use palette index 0 for the areas the game shows
    // through, and drawing those from the live gbPalette[0] means the border is
    // tinted by whatever the game's background colour happens to be -- and follows
    // it as the game changes it, which in dual mode is constantly.
    uint16_t gbSgbBorderBgColor = 0;
    int gbSgbMask = 0;
    int gbSgbPacketState = 0;  // GBSGB_NONE
    int gbSgbBit = 0;
    int gbSgbPacketTimeout = 0;
    int GBSGB_PACKET_TIMEOUT = 66666;
    uint8_t gbSgbPacket[16 * 7];
    int gbSgbPacketNBits = 0;
    int gbSgbPacketByte = 0;
    int gbSgbPacketNumber = 0;
    int gbSgbMultiplayer = 0;
    int gbSgbFourPlayers = 0;
    uint8_t gbSgbNextController = 0x0f;
    uint8_t gbSgbReadingController = 0;
    uint16_t gbSgbSCPPalette[4 * 512];
    uint8_t gbSgbATF[20 * 18];
    uint8_t gbSgbATFList[45 * 20 * 18];
    uint8_t gbSgbScreenBuffer[4160];
    variable_desc gbSgbSaveStruct[10];
    variable_desc gbSgbSaveStructV3[11];

    // ---- state from gbSound.cpp
    gb_effects_config_t gb_effects_config_current;
    // Number of clocks between calls to gbSoundTick(), and the count since
    // the last call.
    int SOUND_CLOCK_TICKS = 280896;
    int soundTicks = 280896;
    Simple_Effects_Buffer * stereo_buffer = 0;
    Gb_Apu * gb_apu = nullptr;
    float soundVolume_ = -1;
    int prevSoundEnable = -1;
    bool declicking = false;
    static constexpr int chan_count = 4;
    static constexpr int ticks_to_time = 2 * GB_APU_OVERCLOCK;
    struct {
        int version;
        gb_apu_state_t apu;
    } state;
    char dummy_state[735 * 2];
    // Old save state support
    variable_desc gbsound_format[56];
    variable_desc gbsound_format2[12];
    variable_desc gbsound_format3[4];
    // New state format
    variable_desc gb_state[22];
};

// The first GB object created that still exists (the frontend's), for
// button press mode's client. Null when there is none.
GB* gbCurrent();

inline bool GB::gbBorderVisible() { return gbBorderOn || gbBorderShown; }

#endif // VBAM_CORE_GB_GB_H_
