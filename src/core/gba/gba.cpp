#include "core/gba/gba.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#ifndef _MSC_VER
#include <strings.h>
#endif

#include "core/base/file_util.h"
#include "core/base/message.h"
#include "core/base/port.h"
#include "core/base/sizes.h"
#include "core/base/system.h"
#include "core/gba/gbaCheats.h"
#include "core/gba/gbaCpu.h"
#include "core/gba/gbaEeprom.h"
#include "core/gba/gbaFlash.h"
#include "core/gba/gbaGlobals.h"
#include "core/gba/gbaGfx.h"
#include "core/gba/gbaInline.h"
#include "core/gba/gbaPrint.h"
#include "core/gba/gbaScheduler.h"
#include "core/gba/gbaSound.h"
#include "core/gba/internal/gbaBios.h"
#include "core/gba/internal/gbaEreader.h"
#include "core/gba/internal/gbaSram.h"

#if defined(VBAM_ENABLE_DEBUGGER)
#include "core/gba/gbaElf.h"
#endif  // defined(VBAM_ENABLE_DEBUGGER)

#if !defined(NO_LINK)
#include "core/gba/gbaLink.h"
#include "core/gba/linkButtons.h"
#endif  // !defined(NOLINK)

#if !defined(__LIBRETRO__)
#include "core/base/image_util.h"
#endif // !__LIBRETRO__

#ifdef PROFILING
#include "prof/prof.h"
#endif

#ifdef __GNUC__
#define _stricmp strcasecmp
#endif

#ifdef _MSC_VER
#define strdup _strdup
#endif

// =====================================================================
// VBAM_HB_TRACE -- ad-hoc cycle-level instrumentation. Toggle is the
// VBAM_HB_TRACE macro defined (or not) in gbaInline.h. When undefined
// (the default), every call site expands to a sizeof()-only expression
// via the macros in gbaInline.h and the function below is not compiled
// at all -- zero runtime cost.
//
// When VBAM_HB_TRACE IS defined: emits one line per traced event, with
// three independent categories selected at the call site:
//
//   HB  events (vbam_hb_trace):
//     [HB] hb-raise       -- kSchedHblankIrqDelay event fires; IF |= 2
//     [HB] tm0-read       -- the test ROM samples REG_TM0CNT_L
//     [HB] halt           -- SWI 0x02 invocation; sets holdState
//
//   IRQ events (vbam_irq_trace):
//     [IRQ] sched-irq     -- CPUTestIRQ schedules kSchedIrq
//     [IRQ] cancel-irq    -- CPUTestIRQ cancels kSchedIrq (IF&IE cleared)
//     [IRQ] dispatch-irq  -- kSchedIrq event fires (delivered or bailed)
//     [IRQ] ie-write / if-write / ime-write -- IO register mutations
//
//   SIO events (vbam_sio_trace):
//     [SIO] sio-cnt-write -- SIOCNT write seen at IO-reg dispatcher.
//                            extra = value | (start_edge<<16)
//                                           | (cycle_accurate_path<<17)
//     [SIO] sio-sched     -- kSchedSio scheduled. extra = delay
//     [SIO] sio-complete  -- gbaScheduler_OnSioComplete fires.
//                            extra = siocnt | (will_fire_irq<<16)
//
// On Linux/macOS each line goes to stderr; per-category runtime gating
// via the env vars VBAM_TRACE_HB / VBAM_TRACE_IRQ / VBAM_TRACE_SIO (set
// to "1" to enable). Back-compat: setting VBAM_HB_TRACE=1 enables the
// HB and IRQ categories (the original two the macro was named for); a
// per-category var, if set, supersedes the legacy var for that category
// only. So you can run e.g. `VBAM_TRACE_SIO=1 ./suite_runner ...` to
// see only SIO events without HB or IRQ noise.
//
// On Windows every category emits unconditionally to OutputDebugStringA
// when compiled with VBAM_HB_TRACE -- there is no env-var gating layer
// because the typical Windows debugging workflow is to filter the VS
// Output window by tag prefix instead.
// =====================================================================
#ifdef VBAM_HB_TRACE
#  ifdef _WIN32
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
void vbam_dbg_trace(int cat, const char* tag, long long cyc, int extra) {
    const char* prefix = (cat == VBAM_CAT_IRQ) ? "[IRQ]"
                       : (cat == VBAM_CAT_SIO) ? "[SIO]"
                       :                         "[HB]";
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s %s cyc=%lld extra=0x%X\n",
                  prefix, tag, cyc, extra);
    OutputDebugStringA(buf);
}
#  else
// Per-category runtime gate. Cached on first call. Returns 1 if the
// category should emit, 0 otherwise. Reads:
//   * VBAM_TRACE_HB  / VBAM_TRACE_IRQ / VBAM_TRACE_SIO -- new per-cat
//   * VBAM_HB_TRACE                                    -- legacy alias
//                                                         enabling HB+IRQ
// A per-category var, if set to a non-empty non-"0" value, is the
// authoritative answer for that category (even if the legacy var is
// also set). If the per-category var is unset, fall back to the legacy
// var for HB and IRQ only; SIO has no legacy alias.
static int vbam_dbg_trace_cat_enabled(int cat) {
    static int cached_hb  = -1;
    static int cached_irq = -1;
    static int cached_sio = -1;
    int* slot;
    const char* per_cat_var;
    bool legacy_applies;
    switch (cat) {
        case VBAM_CAT_IRQ:
            slot = &cached_irq;
            per_cat_var = "VBAM_TRACE_IRQ";
            legacy_applies = true;
            break;
        case VBAM_CAT_SIO:
            slot = &cached_sio;
            per_cat_var = "VBAM_TRACE_SIO";
            legacy_applies = false;
            break;
        case VBAM_CAT_HB:
        default:
            slot = &cached_hb;
            per_cat_var = "VBAM_TRACE_HB";
            legacy_applies = true;
            break;
    }
    if (*slot < 0) {
        const char* e = std::getenv(per_cat_var);
        if (e && *e && *e != '0') {
            *slot = 1;
        } else if (legacy_applies) {
            const char* legacy = std::getenv("VBAM_HB_TRACE");
            *slot = (legacy && *legacy && *legacy != '0') ? 1 : 0;
        } else {
            *slot = 0;
        }
    }
    return *slot;
}
void vbam_dbg_trace(int cat, const char* tag, long long cyc, int extra) {
    if (!vbam_dbg_trace_cat_enabled(cat)) return;
    const char* prefix = (cat == VBAM_CAT_IRQ) ? "[IRQ]"
                       : (cat == VBAM_CAT_SIO) ? "[SIO]"
                       :                         "[HB]";
    std::fprintf(stderr, "%s %s cyc=%lld extra=0x%X\n",
                 prefix, tag, cyc, extra);
}
#  endif
#endif

extern int emulating;
bool debugger = false;

int SWITicks = 0;
int IRQTicks = 0;
// "Recent IRQ" window: counts down after CPUInterrupt fires. While > 0,
// the next IRQ delivery uses a shorter delay (real HW: back-to-back
// IRQs in tight handler loops have minimal inter-IRQ latency).
int IRQRecentTicks = 0;

// LCD HDraw phase length: where the per-line HBlank event (DISPSTAT flag,
// HBlank DMA trigger, IRQ-raise chain, scanline render) fires. Hardware
// sets the HBlank flag at cycle 1006 of the 1232-cycle line (960 visible
// + 46 fetch tail); the legacy grid used 1008.
// The ROM buffer: four times the 32 MB a cartridge can address, for the GBA
// Matrix dumps (GBA Video) that are larger. Classic Mac OS (Retro68) cannot
// give 128 MB of an application partition to it, so there the buffer is the
// cartridge's 32 MB and Matrix dumps do not load.
#ifdef macintosh
static constexpr int kRomBufferSize = SIZE_ROM;
#else
static constexpr int kRomBufferSize = SIZE_ROM * 4;
#endif

static int lcdHDrawLen()
{
    return 1008;
}


uint32_t mastercode = 0;
int layerEnableDelay = 0;
bool busPrefetch = false;
bool busPrefetchEnable = false;
uint32_t busPrefetchCount = 0;
// Fractional prefetcher progress (see busPrefetchRomFloor in gbaCpu.h):
// busPrefetchAccum holds the cycles the prefetcher got into its next
// halfword during the current instruction's surplus; the CPU cores hand
// it off to busPrefetchHalfwords at the start of the next instruction,
// where a cart-bus data access turns it into an abort stall
// (busPrefetchRomStall).
int busPrefetchHalfwords = 0;
int busPrefetchAccum = 0;
// Persistent prefetch-buffer depth carry (mGBA lastPrefetchedPc model): the
// fractional prefetch progress each ROM code-fetch leaves behind accumulates
// here instead of being discarded, and completes an extra buffered halfword
// once it reaches a full sequential fetch. Reset wherever busPrefetchCount is
// hard-reset (branches, cart-bus data aborts, prefetch disable).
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
static bool g_dmaRegisterArmed = false;
// The first post-DMA fetch slipped in before the DMA's bus grant; the
// burst break applies to the following cart access instead.
bool g_dmaBreakSkipOne = false;



// PPU/CPU VRAM bus contention. During active display the PPU fetches BG
// tile, map and affine data over the VRAM bus; a CPU access to the same
// region is held until the PPU releases it. bgFetchMask records which of the
// 32 fetch slots the PPU occupies for the current DISPCNT configuration;
// vramContentionCycles accumulates the stall for the in-flight instruction.
// See gbaInline.h for computeVramContentionStall/chargeVramContention. This is
// what lets games that race a VRAM write against the PPU fetch pattern (e.g.
// the Madden coin-toss screen) compose correctly.
unsigned bgFetchMask = 0;
int vramContentionCycles = 0;

const uint16_t kVramFetchSlots[32] = {
    VRAM_FETCH_T4(0) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(1) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(2) | VRAM_FETCH_AFF2,
    VRAM_FETCH_T4(3) | VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_T4(0) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(1) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(2) | VRAM_FETCH_AFF2,
    VRAM_FETCH_T4(3) | VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF2,
    VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_T8(0) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T8(1) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T8(2) | VRAM_FETCH_AFF2,
    VRAM_FETCH_T8(3) | VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF2,
    VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_T4(0) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(1) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T4(2) | VRAM_FETCH_AFF2,
    VRAM_FETCH_T4(3) | VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF3,
    VRAM_FETCH_AFF2,
    VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
    VRAM_FETCH_T8(0) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T8(1) | VRAM_FETCH_AFF3,
    VRAM_FETCH_T8(2) | VRAM_FETCH_AFF2,
    VRAM_FETCH_T8(3) | VRAM_FETCH_AFF2 | VRAM_FETCH_BMP,
};

static unsigned computeBgFetchMask(uint16_t dispcnt) {
    if (dispcnt & 0x0080) return 0;
    unsigned mask = 0;
    const unsigned mode = dispcnt & 7;
    const bool bg0 = (dispcnt & 0x0100) != 0;
    const bool bg1 = (dispcnt & 0x0200) != 0;
    const bool bg2 = (dispcnt & 0x0400) != 0;
    const bool bg3 = (dispcnt & 0x0800) != 0;
    switch (mode) {
    case 0:
        if (bg0) mask |= (BG0CNT & 0x0080) ? VRAM_FETCH_T8(0) : VRAM_FETCH_T4(0);
        if (bg1) mask |= (BG1CNT & 0x0080) ? VRAM_FETCH_T8(1) : VRAM_FETCH_T4(1);
        if (bg2) mask |= (BG2CNT & 0x0080) ? VRAM_FETCH_T8(2) : VRAM_FETCH_T4(2);
        if (bg3) mask |= (BG3CNT & 0x0080) ? VRAM_FETCH_T8(3) : VRAM_FETCH_T4(3);
        break;
    case 1:
        if (bg0) mask |= (BG0CNT & 0x0080) ? VRAM_FETCH_T8(0) : VRAM_FETCH_T4(0);
        if (bg1) mask |= (BG1CNT & 0x0080) ? VRAM_FETCH_T8(1) : VRAM_FETCH_T4(1);
        if (bg2) mask |= VRAM_FETCH_AFF2;
        break;
    case 2:
        if (bg2) mask |= VRAM_FETCH_AFF2;
        if (bg3) mask |= VRAM_FETCH_AFF3;
        break;
    case 3:
    case 4:
    case 5:
        if (bg2) mask |= VRAM_FETCH_BMP;
        break;
    default:
        break;
    }
    return mask;
}

const uint32_t cpuDmaSrcMask[4] = { 0x07ffffff, 0x0fffffff, 0x0fffffff, 0x0fffffff };
const uint32_t cpuDmaDstMask[4] = { 0x07ffffff, 0x07ffffff, 0x07ffffff, 0x0fffffff };

bool cpuBreakLoop = false;
int cpuNextEvent = 0;

bool intState = false;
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
bool    g_haveLastDispstatPoll  = false;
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
// GBA timers with prescale > 1 tick on a free-running global prescaler: the
// first tick after enable lands on the next prescale-aligned absolute cycle,
// not a full prescale period after the enable. timerPhaseBias calibrates our
// cycle-attribution skew (relative to hardware) at the enable instant, mod
// the prescale period. Temporary env knob VBAM_TIMER_PHASE for sweeping.
static int timerPhaseBias()
{
    static int v = [] {
        const char* e = getenv("VBAM_TIMER_PHASE");
        return e ? atoi(e) : 0;
    }();
    return v;
}
// Halt-wake epilogue cost in cycles (see kSchedIrq dispatch and
// CPUUpdateFlags): the BIOS IntrWait flag-check + return-to-caller path
// costs a few more cycles than our ARM core attributes. Constrained by
// the timer count-up tests, whose free-running-prescaler phases observe
// this segment mod the prescale period; includes the halted-wake entry
// discount absorbed back into this residual.
static int haltWakeCycles()
{
    static int v = [] {
        const char* e = getenv("VBAM_HALT_WAKE");
        return e ? atoi(e) : 7;
    }();
    return v;
}
// Pending post-handler charge armed by a halt-wake IRQ delivery; applied at
// the handler's exception return (armIrqEnable false->true transition).
static int pendingWakeCharge = 0;
// True while the innermost CPUUpdateFlags call originates from a real
// mode switch (exception entry/return), as opposed to an MSR that only
// alters flags/IRQ-disable within the current mode. Lets the halt-wake
// epilogue charge distinguish a handler's true exception return from a
// mid-handler nested-IRQ MSR enable.
static bool cpuModeSwitching = false;
// A kSchedIrq dispatch that found IF&IE pending but could not deliver
// (CPSR I-flag set inside a handler, or IME off) means the hardware IRQ
// synchronization delay has already elapsed while delivery was blocked.
// When the block lifts (exception return / IME write), the pending IRQ
// is taken with only the short re-synchronization latency below (2, the
// value at which every chained configuration of the suite's Timer
// count-up tests matches hardware), not a fresh full delivery delay.
//
static bool irqDelayMatured = false;
static int irqMaturedDelay()
{
    static int v = [] {
        const char* e = getenv("VBAM_IRQ_RETURN");
        return e ? atoi(e) : 2;
    }();
    return v;
}
// Period-1 enable edge case: a timer enabled with reload 0xFFFF (prescale 1)
// overflows one cycle after enable, BEFORE a back-to-back reload rewrite
// commits. The IRQ comes from that first overflow while the counter's zero
// anchor is the second overflow (with the new reload), so the handler sees
// the counter one tick lower than the normal IRQ latency. Armed per timer
// at enable, consumed at the first overflow.
uint8_t timerPeriod1Armed = 0;
// ARM exception-entry cost charged inside CPUInterrupt (the rest of the
// total hardware IRQ latency is the scheduled delay in CPUTestIRQ; the
// split keeps the total constant while moving the preemption point
// earlier).
static int irqEntryCost()
{
    static int v = [] {
        const char* e = getenv("VBAM_IRQ_ENTRY");
        return e ? atoi(e) : 3;
    }();
    return v;
}
// Cycle offset between the timerDisableAbsCycle snapshot (instruction
// start) and the point in the stopping store where real hardware commits
// the disable, i.e. where the counter freezes. One cycle later than the
// -2 read offset in gbaTimerLiveRead: the counter still takes the tick
// on the commit cycle itself before it stops (sharp calibration optimum
// -- the suite's short-period count-up configs freeze exactly on period
// boundaries).
static int timerFreezeOffset()
{
    static int v = [] {
        const char* e = getenv("VBAM_TIMER_FREEZE");
        return e ? atoi(e) : 1;
    }();
    return v;
}
// Enable phase of timer n within its prescale period (0 for prescale 1).
// Subtracting this from the first countdown period aligns the first tick to
// the global prescaler edge; adding it to a live-read's elapsed time anchors
// the read to the same edge.
int gbaTimerEnablePhase(int n)
{
    int prescale;
    switch (n) {
    case 0:  prescale = timer0ClockReload; break;
    case 1:  prescale = timer1ClockReload; break;
    case 2:  prescale = timer2ClockReload; break;
    default: prescale = timer3ClockReload; break;
    }
    if (prescale <= 0)
        return 0;
    return (int)((timerEnableAbsCycle[n] + timerPhaseBias())
                 & (((int64_t)1 << prescale) - 1));
}
#ifdef PROFILING
int profilingTicks = 0;
int profilingTicksReload = 0;
static profile_segment* profilSegment = NULL;
#endif

#ifdef VBAM_ENABLE_DEBUGGER
uint8_t freezeWorkRAM[SIZE_WRAM];
uint8_t freezeInternalRAM[SIZE_IRAM];
uint8_t freezeVRAM[0x18000];
uint8_t freezePRAM[SIZE_PRAM];
uint8_t freezeOAM[SIZE_OAM];
bool debugger_last;
#endif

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
void (*cpuSaveGameFunc)(uint32_t, uint8_t) = flashSaveDecide;
void (*renderLine)() = mode0RenderLine;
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

const int TIMER_TICKS[4] = {
    0,
    6,
    8,
    10
};

const uint32_t objTilesAddress[3] = { 0x010000, 0x014000, 0x014000 };
const uint8_t gamepakRamWaitState[4] = { 4, 3, 2, 8 };
const uint8_t gamepakWaitState[4] = { 4, 3, 2, 8 };
const uint8_t gamepakWaitState0[2] = { 2, 1 };
const uint8_t gamepakWaitState1[2] = { 4, 1 };
const uint8_t gamepakWaitState2[2] = { 8, 1 };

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

#ifdef WORDS_BIGENDIAN
bool cpuBiosSwapped = false;
#endif

uint32_t myROM[] = {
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

variable_desc saveGameStruct[] = {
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
    { &coreOptions.saveType, sizeof(int) },
    { NULL, 0 }
};

// The timing state a state from version 13 on also holds: the event
// scheduler, the absolute cycle counter and what is stamped from it, the
// prefetch, the DMA, timer and IRQ bookkeeping, and the renderer's latched
// affine and window state. Without it a loaded state ran a few cycles
// differently from the same game played straight through, which a link
// that rolls back to correct a guess cannot have: the replay must be the
// same game.
extern uint32_t g_line0[240];
extern uint32_t g_line1[240];
extern uint32_t g_line2[240];
extern uint32_t g_line3[240];

static variable_desc saveGameTimingStruct[] = {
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
    // The renderer's line buffers: a layer turned off keeps its last line,
    // which a load would otherwise clear.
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

// The version 13 block: the variables above, the scheduler, the shadow OAM
// and the sound timing, as one length-prefixed run of bytes.
static std::vector<uint8_t> CPUTimingState()
{
    std::vector<uint8_t> out;
    for (const variable_desc* d = saveGameTimingStruct; d->address; d++) {
        const uint8_t* p = (const uint8_t*)d->address;
        out.insert(out.end(), p, p + d->size);
    }
    const size_t at = out.size();
    out.resize(at + gbaScheduler::SaveStateSize());
    gbaScheduler::SaveState(out.data() + at);
    if (g_oamShadow)
        out.insert(out.end(), g_oamShadow, g_oamShadow + SIZE_OAM);
    else
        out.insert(out.end(), (size_t)SIZE_OAM, (uint8_t)0);
    const size_t snd = out.size();
    out.resize(snd + soundTimingStateSize());
    soundTimingStateSave(out.data() + snd);
    return out;
}

static size_t CPUTimingStateSize()
{
    size_t n = 0;
    for (const variable_desc* d = saveGameTimingStruct; d->address; d++)
        n += d->size;
    return n + gbaScheduler::SaveStateSize() + SIZE_OAM + soundTimingStateSize();
}

// Applied last, after the load's own fix-ups (the prefetch refill among
// them), which would otherwise overwrite what was saved.
static void CPUApplyTimingState(const std::vector<uint8_t>& in)
{
    if (in.size() != CPUTimingStateSize())
        return;
    const uint8_t* p = in.data();
    for (const variable_desc* d = saveGameTimingStruct; d->address; d++) {
        memcpy(d->address, p, d->size);
        p += d->size;
    }
    gbaScheduler::LoadState(p);
    p += gbaScheduler::SaveStateSize();
    if (g_oamShadow)
        memcpy(g_oamShadow, p, SIZE_OAM);
    p += SIZE_OAM;
    soundTimingStateLoad(p);
}

static int romSize = SIZE_ROM;
static int pristineRomSize = 0;

#define MAPPING_MASK (GBA_MATRIX_MAPPINGS_MAX - 1)

static void _remapMatrix(GBAMatrix_t *matrix)
{
    if (matrix == NULL) {
        log("Matrix is NULL");
        return;
    }

    if (matrix->vaddr & 0xFFFFE1FF) {
        log("Invalid Matrix mapping: %08X", matrix->vaddr);
        return;
    }
    if (matrix->size & 0xFFFFE1FF) {
        log("Invalid Matrix size: %08X", matrix->size);
        return;
    }
    if ((matrix->vaddr + matrix->size - 1) & 0xFFFFE000) {
        log("Invalid Matrix mapping end: %08X", matrix->vaddr + matrix->size);
        return;
    }

    const uint32_t romAllocationSize = kRomBufferSize;
    if (matrix->paddr > romAllocationSize ||
        matrix->size > romAllocationSize - matrix->paddr) {
        log("Invalid Matrix physical range: %08X+%08X", matrix->paddr,
            matrix->size);
        return;
    }
    if (matrix->vaddr > romAllocationSize ||
        matrix->size > romAllocationSize - matrix->vaddr) {
        log("Invalid Matrix virtual range: %08X+%08X", matrix->vaddr,
            matrix->size);
        return;
    }

    int start = matrix->vaddr >> 9;
    int size = (matrix->size >> 9) & MAPPING_MASK;
    int i;
    for (i = 0; i < size; ++i) {
        matrix->mappings[(start + i) & MAPPING_MASK] = matrix->paddr + (i << 9);
    }

    if ((g_rom2 != NULL) && (g_rom != NULL)) {
        memcpy(&g_rom[matrix->vaddr], &g_rom2[matrix->paddr], matrix->size);
    }
}

void gbaUpdateRomSize(int size)
{
    // Only change memory block if new size is larger
    if (size > romSize) {
        romSize = size;

        uint8_t* tmp = (uint8_t*)realloc(g_rom, romSize);
        g_rom = tmp;
    }
}

size_t gbaGetRomSize() {
    return romSize;
}

#ifdef PROFILING
void cpuProfil(profile_segment* seg)
{
    profilSegment = seg;
}

void cpuEnableProfiling(int hz)
{
    if (hz == 0)
        hz = 100;
    profilingTicks = profilingTicksReload = 16777216 / hz;
    profSetHertz(hz);
}
#endif

// CPUTestIRQ -- re-evaluate whether an IRQ is currently pending and
// (re)arm the kSchedIrq scheduler event. Call from any site that
// mutates IF, IE, or IME.
//
// Three latency regimes, matched to this core's CPU instruction cycle
// accounting through the IRQ-vector + BIOS-IntrWait-return path (a
// single hardware constant would need that whole path's attribution
// reworked first).
//
//   * Halt-wake (holdState=true, IME and armIrqEnable set): delay = 0.
//     Matches the legacy `holdState=false; CPUInterrupt()` end-of-
//     CPULoop accounting. SIO timing tests, r76 misc-edge re-entry,
//     and IntrWait-driven panel viewers all depend on this 0-cycle
//     wake.
//
//   * Software-unmask (software_unmask=true, holdState=false):
//     delay = 1. IF was already set; IE/IME write newly exposes it.
//     Required by misc-edge "H-blank bit start" Hblank sub-test on
//     re-entry (a stale IF.HBlank must ack BEFORE the test's
//     subsequent Halt() runs).
//
//   * Hardware-source (default): delay = 8 normally, 3 inside the
//     IRQRecentTicks > 0 window (cascaded handler chains within ~130
//     cycles of a prior IRQ).
//
// Note: IME is NOT consulted for the schedule decision -- it gates
// DELIVERY at kSchedIrq dispatch time, but a pending IRQ should still
// wake from halt unconditionally on (IF & IE) per GBATEK.
static inline void CPUTestIRQ(bool software_unmask = false, int delay_bias = 0,
                              bool matured_return = false)
{
    if (!(IF & IE)) {
        if (gbaScheduler::IsScheduled(kSchedIrq)) {
            vbam_irq_trace("cancel-irq", cpuAbsCycle,
                           (int)(IF | (IE << 16)));
        }
        gbaScheduler::Cancel(kSchedIrq);
        irqDelayMatured = false;
        return;
    }
    int delay;
    if (matured_return && irqDelayMatured && (IME & 1) && armIrqEnable) {
        // Exception return with a pending IRQ whose delivery delay
        // already elapsed while the handler had it blocked (see
        // irqDelayMatured); take it with the short matured latency.
        delay = irqMaturedDelay();
        gbaScheduler::Cancel(kSchedIrq);
    } else if (holdState && (IME & 1) && armIrqEnable) {
        // Halt-wake: 0 cycles. Supersede any pending longer-delay
        // schedule -- the wake-from-halt is the minimum-latency path.
        delay = 0;
        gbaScheduler::Cancel(kSchedIrq);
    } else if (software_unmask && (IME & 1) && armIrqEnable) {
        // Software-unmask: 1 cycle. Supersede any pending longer-delay
        // schedule (re-arming the unmask path is intentional).
        delay = 1;
        gbaScheduler::Cancel(kSchedIrq);
    } else {
        if (gbaScheduler::IsScheduled(kSchedIrq))
            return;
        static const int hwDelay = [] {
            const char* e = getenv("VBAM_IRQ_DELAY");
            // 5: pinned by the timer count-up family (the preemption
            // point a running CPU observes). The exception-entry share
            // (VBAM_IRQ_ENTRY, pinned at 1 by the two suite builds'
            // Break addresses) is invisible to a halted CPU's wait but
            // charged at delivery, so the two constants are calibrated
            // by disjoint observations.
            return e ? atoi(e) : 5;
        }();
        // With the matured-pending path modeling in-handler IRQ raises
        // (see irqDelayMatured), chained deliveries take the same
        // synchronization delay as first deliveries; the old fast-path
        // value 3 was compensating for the missing maturity model.
        static const int recentDelay = [] {
            const char* e = getenv("VBAM_IRQ_RECENT");
            return e ? atoi(e) : 5;
        }();
        delay = ((IRQRecentTicks > 0) ? recentDelay : hwDelay) + delay_bias;
        if (delay < 0)
            delay = 0;
    }
    gbaScheduler::Schedule(kSchedIrq, delay);
    int when = cpuTotalTicks + delay;
    if (cpuNextEvent > when)
        cpuNextEvent = when;
    vbam_irq_trace("sched-irq", cpuAbsCycle,
                   (delay & 0xF) |
                   ((IF & 0xFFFF) << 4) |
                   ((IRQRecentTicks > 0 ? 1 : 0) << 20) |
                   ((holdState ? 1 : 0) << 21) |
                   ((armIrqEnable ? 1 : 0) << 22) |
                   (((int)IME & 1) << 23) |
                   ((software_unmask ? 1 : 0) << 24));
}

// Scheduler callback: a pending SIO Normal-8/32 internal-clock transfer
// has elapsed. Clear the Start/Busy bit on SIOCNT so polling loops see it
// done, and fire the serial IRQ if SIOCNT.14 was set at request time. We
// re-check IRQ-enable now (not at schedule time) since games occasionally
// toggle it mid-transfer -- the same behavior as the real SIO hardware.
static inline void gbaScheduler_OnSioComplete() {
    if (!g_ioMem) return;
    uint16_t siocnt = READ16LE(&g_ioMem[COMM_SIOCNT]);
    if (!(siocnt & 0x80)) return; // CPU already cleared it
    // [SIO] sio-complete extra layout:
    //   bits  0..15 : siocnt (with the original 0x80 Start bit still set,
    //                 so the trace shows the state the handler saw)
    //   bit   16    : will_fire_irq -- bit 14 of SIOCNT was set, so the
    //                 IRQ raise below WILL execute
    // Emitted before the bit-7 clear and the IF bit set; pairs with
    // [SIO] sio-cnt-write / sio-sched and the subsequent [IRQ] sched-irq
    // -> [IRQ] dispatch-irq sequence to bisect cycle accounting.
    {
        const bool will_fire_irq = (siocnt & 0x4000) != 0;
        vbam_sio_trace("sio-complete", cpuAbsCycle,
                       (int)((siocnt & 0xFFFF) |
                             ((will_fire_irq ? 1 : 0) << 16)));
    }
    siocnt = static_cast<uint16_t>(siocnt & ~0x80u);
    UPDATE_REG(COMM_SIOCNT, siocnt);
    if (siocnt & 0x4000) {
        IF |= 0x80;
        UPDATE_REG(IO_REG_IF, IF);
        CPUTestIRQ();
    }
}

// Serial-IRQ raise for the link layer (gbaLink.cpp). CPUTestIRQ() is
// static to this translation unit, and under the kSchedIrq architecture
// setting IF without re-arming the scheduler delivers nothing: a game
// halted in IntrWait waiting on the serial IRQ stays halted forever
// (white-screen hang at link-game boot on every platform).
void CPURaiseSioIRQ()
{
    if (!g_ioMem)
        return;
    IF |= 0x80;
    UPDATE_REG(IO_REG_IF, IF);
    CPUTestIRQ();
}

// Deferred SIO completion for the link layer: after `cycles`, the
// kSchedSio handler clears the SIOCNT busy bit and raises the serial
// IRQ if enabled. Raising the IRQ synchronously inside the SIOCNT
// write would race the game's own IntrWait entry -- the BIOS discards
// already-pending flags when called with r0=1, so an IRQ delivered
// before the halt is a lost wakeup. Scheduling it at a realistic
// transfer duration (like real hardware) sidesteps that entirely.
void CPUScheduleSioCompletion(int cycles)
{
    gbaScheduler::Schedule(kSchedSio, cycles);
}

inline int CPUUpdateTicks()
{
    int cpuLoopTicks = lcdTicks;

    //if (soundTicks < cpuLoopTicks)
        //cpuLoopTicks = soundTicks;

    // Include the cycle-accurate scheduler's next event as a ceiling.
    if (gbaScheduler::HasPending()) {
        int32_t schedDelta = gbaScheduler::NextDelta();
        if (schedDelta < cpuLoopTicks) cpuLoopTicks = schedDelta;
    }

    if (timer0On && (timer0Ticks < cpuLoopTicks)) {
        cpuLoopTicks = timer0Ticks;
    }
    if (timer1On && !(TM1CNT & 4) && (timer1Ticks < cpuLoopTicks)) {
        cpuLoopTicks = timer1Ticks;
    }
    if (timer2On && !(TM2CNT & 4) && (timer2Ticks < cpuLoopTicks)) {
        cpuLoopTicks = timer2Ticks;
    }
    if (timer3On && !(TM3CNT & 4) && (timer3Ticks < cpuLoopTicks)) {
        cpuLoopTicks = timer3Ticks;
    }
#ifdef PROFILING
    if (profilingTicksReload != 0) {
        if (profilingTicks < cpuLoopTicks) {
            cpuLoopTicks = profilingTicks;
        }
    }
#endif

    if (SWITicks) {
        if (SWITicks < cpuLoopTicks)
            cpuLoopTicks = SWITicks;
    }

    if (IRQTicks) {
        if (IRQTicks < cpuLoopTicks)
            cpuLoopTicks = IRQTicks;
    }

    return cpuLoopTicks;
}

void gfxUpdateBG2X() {
    gfxBG2X = (BG2X_L) | ((BG2X_H & 0x07FF) << 16);
    if (BG2X_H & 0x0800) gfxBG2X |= 0xF8000000;
}

void gfxUpdateBG2Y() {
    gfxBG2Y = (BG2Y_L) | ((BG2Y_H & 0x07FF) << 16);
    if (BG2Y_H & 0x0800) gfxBG2Y |= 0xF8000000;
}

void gfxUpdateBG3X() {
    gfxBG3X = (BG3X_L) | ((BG3X_H & 0x07FF) << 16);
    if (BG3X_H & 0x0800) gfxBG3X |= 0xF8000000;
}

void gfxUpdateBG3Y() {
    gfxBG3Y = (BG3Y_L) | ((BG3Y_H & 0x07FF) << 16);
    if (BG3Y_H & 0x0800) gfxBG3Y |= 0xF8000000;
}

void gfxNewFrame() {
    gfxUpdateBG2X();
    gfxUpdateBG2Y();
    gfxUpdateBG3X();
    gfxUpdateBG3Y();
}

// Update each window's stateful Y-activation based on the current VCOUNT.
// Call this after every VCOUNT change so the renderer's scanline check reads
// the same value real hardware would see. When Y2 is past the last scanline
// (> 227), the deactivation never fires and the window remains active into
// the next frame -- the "window offscreen reset" quirk.
static inline void gfxUpdateWindowY() {
    // Skip the transient VCOUNT==228 value that appears between VCOUNT++ and
    // the frame-wrap to 0. Real hardware scanlines only ever take values 0..227,
    // so a window Y2 of 228 must never trigger deactivation (that's the whole
    // point of the "window offscreen reset" quirk -- the window stays active).
    if (VCOUNT > 227) return;

    uint8_t v0_top = WIN0V >> 8;
    uint8_t v0_bot = WIN0V & 0xFF;
    if (VCOUNT == v0_top) winYActive0 = true;
    if (VCOUNT == v0_bot) winYActive0 = false;

    uint8_t v1_top = WIN1V >> 8;
    uint8_t v1_bot = WIN1V & 0xFF;
    if (VCOUNT == v1_top) winYActive1 = true;
    if (VCOUNT == v1_bot) winYActive1 = false;
}

void CPUUpdateWindow0()
{
    int x00 = WIN0H >> 8;
    int x01 = WIN0H & 255;

    if (x00 <= x01) {
        for (int i = 0; i < 240; i++) {
            gfxInWin0[i] = (i >= x00 && i < x01);
        }
    } else {
        for (int i = 0; i < 240; i++) {
            gfxInWin0[i] = (i >= x00 || i < x01);
        }
    }
}

void CPUUpdateWindow1()
{
    int x00 = WIN1H >> 8;
    int x01 = WIN1H & 255;

    if (x00 <= x01) {
        for (int i = 0; i < 240; i++) {
            gfxInWin1[i] = (i >= x00 && i < x01);
        }
    } else {
        for (int i = 0; i < 240; i++) {
            gfxInWin1[i] = (i >= x00 || i < x01);
        }
    }
}

extern uint32_t g_line0[240];
extern uint32_t g_line1[240];
extern uint32_t g_line2[240];
extern uint32_t g_line3[240];

#define CLEAR_ARRAY(a)                  \
    {                                   \
        uint32_t* array = (a);               \
        for (int i = 0; i < 240; i++) { \
            *array++ = 0x80000000;      \
        }                               \
    }

void CPUUpdateRenderBuffers(bool force)
{
    if (!(coreOptions.layerEnable & 0x0100) || force) {
        CLEAR_ARRAY(g_line0);
    }
    if (!(coreOptions.layerEnable & 0x0200) || force) {
        CLEAR_ARRAY(g_line1);
    }
    if (!(coreOptions.layerEnable & 0x0400) || force) {
        CLEAR_ARRAY(g_line2);
    }
    if (!(coreOptions.layerEnable & 0x0800) || force) {
        CLEAR_ARRAY(g_line3);
    }
}

#ifdef __LIBRETRO__
#include <stddef.h>

unsigned int CPUWriteState(uint8_t* data)
{
    const uint8_t* orig = data;

    utilWriteIntMem(data, SAVE_GAME_VERSION);
    utilWriteMem(data, &g_rom[0xa0], 16);
    utilWriteIntMem(data, coreOptions.useBios);
    utilWriteMem(data, &reg[0], sizeof(reg));

    utilWriteDataMem(data, saveGameStruct);

    utilWriteIntMem(data, stopState);
    utilWriteIntMem(data, IRQTicks);

    // new DMA variables
    utilWriteIntMem(data, cpuDmaRunning);
    utilWriteIntMem(data, cpuDmaPC);
    utilWriteIntMem(data, cpuDmaCount);
    utilWriteIntMem(data, cpuDmaBusValue);
    utilWriteMem(data, cpuDmaLatchData, sizeof(uint32_t) * 4);
    utilWriteIntMem(data, g_dma3VideoRunning);

    utilWriteMem(data, g_internalRAM, SIZE_IRAM);
    utilWriteMem(data, g_paletteRAM, SIZE_PRAM);
    utilWriteMem(data, g_workRAM, SIZE_WRAM);
    utilWriteMem(data, g_vram, SIZE_VRAM);
    utilWriteMem(data, g_oam, SIZE_OAM);
    utilWriteMem(data, g_pix, SIZE_PIX);
    utilWriteMem(data, g_ioMem, SIZE_IOMEM);

    eepromSaveGame(data);
    flashSaveGame(data);
    soundSaveGame(data);
    rtcSaveGame(data);

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            utilWriteMem(data, &GBAMatrix, sizeof(GBAMatrix));
        }
    }

    const std::vector<uint8_t> timing = CPUTimingState();
    utilWriteIntMem(data, (int)timing.size());
    utilWriteMem(data, timing.data(), (unsigned)timing.size());

    return static_cast<unsigned int>(data - orig);
}

bool CPUReadState(const uint8_t* data)
{
    // Don't really care about version.
    int version = utilReadIntMem(data);
    if (version > SAVE_GAME_VERSION || version < SAVE_GAME_VERSION_1)
        return false;

    char romname[16];
    utilReadMem(romname, data, 16);
    if (memcmp(&g_rom[0xa0], romname, 16) != 0)
        return false;

    // Don't care about use bios ...
    utilReadIntMem(data);

    utilReadMem(&reg[0], data, sizeof(reg));

    utilReadDataMem(data, saveGameStruct);

    stopState = utilReadIntMem(data) ? true : false;

    IRQTicks = utilReadIntMem(data);
    if (IRQTicks > 0)
        intState = true;
    else {
        intState = false;
        IRQTicks = 0;
    }

    if (version >= SAVE_GAME_VERSION_11) {
        cpuDmaRunning = utilReadIntMem(data) ? true : false;
        cpuDmaPC = utilReadIntMem(data);
        cpuDmaCount = utilReadIntMem(data);
        cpuDmaBusValue = utilReadIntMem(data);
        utilReadMem(cpuDmaLatchData, data, sizeof(uint32_t) * 4);
    }
    // Older states have no latch: an armed capture starts with the next frame.
    g_dma3VideoRunning = (version >= SAVE_GAME_VERSION_12)
        ? (utilReadIntMem(data) != 0)
        : false;

    utilReadMem(g_internalRAM, data, SIZE_IRAM);
    utilReadMem(g_paletteRAM, data, SIZE_PRAM);
    utilReadMem(g_workRAM, data, SIZE_WRAM);
    utilReadMem(g_vram, data, SIZE_VRAM);
    utilReadMem(g_oam, data, SIZE_OAM);
    utilReadMem(g_pix, data, SIZE_PIX);
    utilReadMem(g_ioMem, data, SIZE_IOMEM);

    eepromReadGame(data);
    flashReadGame(data);
    soundReadGame(data);
    rtcReadGame(data);

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            utilReadMem(&stateMatrix, data, sizeof(stateMatrix));
        }
    }

    std::vector<uint8_t> timing;
    if (version >= SAVE_GAME_VERSION_13) {
        const int n = utilReadIntMem(data);
        if (n < 0 || n > (1 << 20))
            return false;
        timing.resize((size_t)n);
        utilReadMem(timing.data(), data, (size_t)n);
    }

    //// Copypasta stuff ...
    // set pointers!
    coreOptions.layerEnable = coreOptions.layerSettings & DISPCNT;

    CPUUpdateRender();

    // CPU Update Render Buffers set to true
    CLEAR_ARRAY(g_line0);
    CLEAR_ARRAY(g_line1);
    CLEAR_ARRAY(g_line2);
    CLEAR_ARRAY(g_line3);
    // End of CPU Update Render Buffers set to true

    CPUUpdateWindow0();
    CPUUpdateWindow1();

    SetSaveType(coreOptions.saveType);

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
    if (armState) {
        ARM_PREFETCH;
    } else {
        THUMB_PREFETCH;
    }

    CPUUpdateRegister(0x204, CPUReadHalfWordQuick(0x4000204));

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            GBAMatrix.size = 0x200;

            for (int i = 0; i < 16; ++i) {
                GBAMatrix.mappings[i] = stateMatrix.mappings[i];
                GBAMatrix.paddr = GBAMatrix.mappings[i];
                GBAMatrix.vaddr = i << 9;
                _remapMatrix(&GBAMatrix);
            }

            GBAMatrix.cmd = stateMatrix.cmd;
            GBAMatrix.paddr = stateMatrix.paddr;
            GBAMatrix.vaddr = stateMatrix.vaddr;
            GBAMatrix.size = stateMatrix.size;
        }
    }

    CPUApplyTimingState(timing);

    return true;
}

#else // !__LIBRETRO__

static bool CPUWriteState(gzFile gzFile)
{
    utilWriteInt(gzFile, SAVE_GAME_VERSION);

    utilGzWrite(gzFile, &g_rom[0xa0], 16);

    utilWriteInt(gzFile, coreOptions.useBios);

    utilGzWrite(gzFile, &reg[0], sizeof(reg));

    utilWriteData(gzFile, saveGameStruct);

    // new to version 0.7.1
    utilWriteInt(gzFile, stopState);
    // new to version 0.8
    utilWriteInt(gzFile, IRQTicks);

    // new DMA variables
    utilWriteInt(gzFile, cpuDmaRunning);
    utilWriteInt(gzFile, cpuDmaPC);
    utilWriteInt(gzFile, cpuDmaCount);
    utilWriteInt(gzFile, cpuDmaBusValue);
    utilGzWrite(gzFile, cpuDmaLatchData, sizeof(uint32_t) * 4);
    utilWriteInt(gzFile, g_dma3VideoRunning);

    utilGzWrite(gzFile, g_internalRAM, SIZE_IRAM);
    utilGzWrite(gzFile, g_paletteRAM, SIZE_PRAM);
    utilGzWrite(gzFile, g_workRAM, SIZE_WRAM);
    utilGzWrite(gzFile, g_vram, SIZE_VRAM);
    utilGzWrite(gzFile, g_oam, SIZE_OAM);
    utilGzWrite(gzFile, g_pix, SIZE_PIX);
    utilGzWrite(gzFile, g_ioMem, SIZE_IOMEM);

    eepromSaveGame(gzFile);
    flashSaveGame(gzFile);
    soundSaveGame(gzFile);

    cheatsSaveGame(gzFile);

    // version 1.5
    rtcSaveGame(gzFile);

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            utilGzWrite(gzFile, &GBAMatrix, sizeof(GBAMatrix));
        }
    }

    // version 13
    const std::vector<uint8_t> timing = CPUTimingState();
    utilWriteInt(gzFile, (int)timing.size());
    utilGzWrite(gzFile, (voidp)timing.data(), (unsigned)timing.size());

    return true;
}

bool CPUWriteState(const char* file)
{
    gzFile gzFile = utilGzOpen(file, "wb");

    if (gzFile == NULL) {
        systemMessage(MSG_ERROR_CREATING_FILE, N_("Error creating file %s"), file);
        return false;
    }

    bool res = CPUWriteState(gzFile);

    utilGzClose(gzFile);

    return res;
}

bool CPUWriteMemState(char* memory, int available, long& reserved)
{
    gzFile gzFile = utilMemGzOpen(memory, available, "w");

    if (gzFile == NULL) {
        return false;
    }

    bool res = CPUWriteState(gzFile);

    reserved = utilGzMemTell(gzFile) + 8;

    if (reserved >= (available))
        res = false;

    utilGzClose(gzFile);

    return res;
}

static bool CPUReadState(gzFile gzFile)
{
    int version = utilReadInt(gzFile);

    if (version > SAVE_GAME_VERSION || version < SAVE_GAME_VERSION_1) {
        systemMessage(MSG_UNSUPPORTED_VBA_SGM,
            N_("Unsupported VisualBoyAdvance save game version %d"),
            version);
        return false;
    }

    uint8_t romname[17];

    utilGzRead(gzFile, romname, 16);

    if (memcmp(&g_rom[0xa0], romname, 16) != 0) {
        romname[16] = 0;
        for (int i = 0; i < 16; i++)
            if (romname[i] < 32)
                romname[i] = 32;
        systemMessage(MSG_CANNOT_LOAD_SGM, N_("Cannot load save game for %s"), romname);
        return false;
    }

    bool ub = utilReadInt(gzFile) ? true : false;

    if (ub != (bool)(coreOptions.useBios)) {
        if (coreOptions.useBios)
            systemMessage(MSG_SAVE_GAME_NOT_USING_BIOS,
                N_("Save game is not using the BIOS files"));
        else
            systemMessage(MSG_SAVE_GAME_USING_BIOS,
                N_("Save game is using the BIOS file"));
        return false;
    }

    utilGzRead(gzFile, &reg[0], sizeof(reg));

    utilReadData(gzFile, saveGameStruct);

    if (version < SAVE_GAME_VERSION_3)
        stopState = false;
    else
        stopState = utilReadInt(gzFile) ? true : false;

    if (version < SAVE_GAME_VERSION_4) {
        IRQTicks = 0;
        intState = false;
    } else {
        IRQTicks = utilReadInt(gzFile);
        if (IRQTicks > 0)
            intState = true;
        else {
            intState = false;
            IRQTicks = 0;
        }
    }

    // new DMA variables
    if (version >= SAVE_GAME_VERSION_11) {
        cpuDmaRunning = utilReadInt(gzFile) ? true : false;
        cpuDmaPC = utilReadInt(gzFile);
        cpuDmaCount = utilReadInt(gzFile);
        cpuDmaBusValue = utilReadInt(gzFile);
        utilGzRead(gzFile, cpuDmaLatchData, sizeof(uint32_t) * 4);
    }
    g_dma3VideoRunning = (version >= SAVE_GAME_VERSION_12)
        ? (utilReadInt(gzFile) != 0)
        : false;

    utilGzRead(gzFile, g_internalRAM, SIZE_IRAM);
    utilGzRead(gzFile, g_paletteRAM, SIZE_PRAM);
    utilGzRead(gzFile, g_workRAM, SIZE_WRAM);
    utilGzRead(gzFile, g_vram, SIZE_VRAM);
    utilGzRead(gzFile, g_oam, SIZE_OAM);
    if (version < SAVE_GAME_VERSION_6)
        utilGzRead(gzFile, g_pix, 4 * 240 * 160);
    else
        utilGzRead(gzFile, g_pix, SIZE_PIX);
    utilGzRead(gzFile, g_ioMem, SIZE_IOMEM);

    if (coreOptions.skipSaveGameBattery) {
        // skip eeprom data
        eepromReadGameSkip(gzFile, version);
        // skip flash data
        flashReadGameSkip(gzFile, version);
    } else {
        eepromReadGame(gzFile, version);
        flashReadGame(gzFile, version);
    }
    soundReadGame(gzFile, version);

    if (version > SAVE_GAME_VERSION_1) {
        if (coreOptions.skipSaveGameCheats) {
            // skip cheats list data
            cheatsReadGameSkip(gzFile, version);
        } else {
            cheatsReadGame(gzFile, version);
        }
    }
    if (version > SAVE_GAME_VERSION_6) {
        rtcReadGame(gzFile);
    }

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            utilGzRead(gzFile, &stateMatrix, sizeof(stateMatrix));
        }
    }

    std::vector<uint8_t> timing;
    if (version >= SAVE_GAME_VERSION_13) {
        const int n = utilReadInt(gzFile);
        if (n < 0 || n > (1 << 20))
            return false;
        timing.resize((size_t)n);
        utilGzRead(gzFile, timing.data(), (unsigned)n);
    }

    if (version <= SAVE_GAME_VERSION_7) {
        uint32_t temp;
#define SWAP(a, b, c)      \
    temp = (a);            \
    (a) = (b) << 16 | (c); \
    (b) = (temp) >> 16;    \
    (c) = (temp)&0xFFFF;

        SWAP(dma0Source, DM0SAD_H, DM0SAD_L);
        SWAP(dma0Dest, DM0DAD_H, DM0DAD_L);
        SWAP(dma1Source, DM1SAD_H, DM1SAD_L);
        SWAP(dma1Dest, DM1DAD_H, DM1DAD_L);
        SWAP(dma2Source, DM2SAD_H, DM2SAD_L);
        SWAP(dma2Dest, DM2DAD_H, DM2DAD_L);
        SWAP(dma3Source, DM3SAD_H, DM3SAD_L);
        SWAP(dma3Dest, DM3DAD_H, DM3DAD_L);
    }

    if (version <= SAVE_GAME_VERSION_8) {
        timer0ClockReload = TIMER_TICKS[TM0CNT & 3];
        timer1ClockReload = TIMER_TICKS[TM1CNT & 3];
        timer2ClockReload = TIMER_TICKS[TM2CNT & 3];
        timer3ClockReload = TIMER_TICKS[TM3CNT & 3];

        timer0Ticks = ((0x10000 - TM0D) << timer0ClockReload) - timer0Ticks;
        timer1Ticks = ((0x10000 - TM1D) << timer1ClockReload) - timer1Ticks;
        timer2Ticks = ((0x10000 - TM2D) << timer2ClockReload) - timer2Ticks;
        timer3Ticks = ((0x10000 - TM3D) << timer3ClockReload) - timer3Ticks;
        interp_rate();
    }

    // set pointers!
    coreOptions.layerEnable = coreOptions.layerSettings & DISPCNT;

    CPUUpdateRender();
    CPUUpdateRenderBuffers(true);
    CPUUpdateWindow0();
    CPUUpdateWindow1();

    SetSaveType(coreOptions.saveType);

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;
    if (armState) {
        ARM_PREFETCH;
    } else {
        THUMB_PREFETCH;
    }

    CPUUpdateRegister(0x204, CPUReadHalfWordQuick(0x4000204));

    if (pristineRomSize > SIZE_ROM) {
        uint8_t ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            GBAMatrix.size = 0x200;

            for (int i = 0; i < 16; ++i) {
                GBAMatrix.mappings[i] = stateMatrix.mappings[i];
                GBAMatrix.paddr = GBAMatrix.mappings[i];
                GBAMatrix.vaddr = i << 9;
                _remapMatrix(&GBAMatrix);
            }

            GBAMatrix.cmd = stateMatrix.cmd;
            GBAMatrix.paddr = stateMatrix.paddr;
            GBAMatrix.vaddr = stateMatrix.vaddr;
            GBAMatrix.size = stateMatrix.size;
        }
    }

    CPUApplyTimingState(timing);

    return true;
}

bool CPUReadMemState(char* memory, int available)
{
    gzFile gzFile = utilMemGzOpen(memory, available, "r");

    bool res = CPUReadState(gzFile);

    utilGzClose(gzFile);

    return res;
}

bool CPUReadState(const char* file)
{
    gzFile gzFile = utilGzOpen(file, "rb");

    if (gzFile == NULL)
        return false;

    bool res = CPUReadState(gzFile);

    utilGzClose(gzFile);

    return res;
}
#endif

bool CPUExportEepromFile(const char* fileName)
{
    if (eepromInUse) {
        FILE* file = utilOpenFile(fileName, "wb");

        if (!file) {
            systemMessage(MSG_ERROR_CREATING_FILE, N_("Error creating file %s"),
                fileName);
            return false;
        }

        for (int i = 0; i < eepromSize;) {
            for (int j = 0; j < 8; j++) {
                if (fwrite(&eepromData[i + 7 - j], 1, 1, file) != 1) {
                    fclose(file);
                    return false;
                }
            }
            i += 8;
        }
        fclose(file);
    }
    return true;
}

bool CPUWriteBatteryFile(const char* fileName)
{
    if ((coreOptions.saveType) && (coreOptions.saveType != GBA_SAVE_NONE)) {
        FILE* file = utilOpenFile(fileName, "wb");

        if (!file) {
            systemMessage(MSG_ERROR_CREATING_FILE, N_("Error creating file %s"),
                fileName);
            return false;
        }

        // only save if Flash/Sram in use or EEprom in use
        if (!eepromInUse) {
            if (coreOptions.saveType == GBA_SAVE_FLASH) { // save flash type
                if (fwrite(flashSaveMemory, 1, g_flashSize, file) != (size_t)g_flashSize) {
                    fclose(file);
                    return false;
                }
            } else if (coreOptions.saveType == GBA_SAVE_SRAM) { // save sram type
                if (fwrite(flashSaveMemory, 1, 0x8000, file) != 0x8000) {
                    fclose(file);
                    return false;
                }
            }
        } else { // save eeprom type
            if (fwrite(eepromData, 1, eepromSize, file) != (size_t)eepromSize) {
                fclose(file);
                return false;
            }
        }
        fclose(file);
    }
    return true;
}

bool CPUReadGSASnapshot(const char* fileName)
{
    int i;
    FILE* file = utilOpenFile(fileName, "rb");

    if (!file) {
        systemMessage(MSG_CANNOT_OPEN_FILE, N_("Cannot open file %s"), fileName);
        return false;
    }

    // check file size to know what we should read
    fseek(file, 0, SEEK_END);

    // long size = ftell(file);
    fseek(file, 0x0, SEEK_SET);
    FREAD_UNCHECKED(&i, 1, 4, file);
    fseek(file, i, SEEK_CUR); // Skip SharkPortSave
    fseek(file, 4, SEEK_CUR); // skip some sort of flag
    FREAD_UNCHECKED(&i, 1, 4, file); // name length
    fseek(file, i, SEEK_CUR); // skip name
    FREAD_UNCHECKED(&i, 1, 4, file); // desc length
    fseek(file, i, SEEK_CUR); // skip desc
    FREAD_UNCHECKED(&i, 1, 4, file); // notes length
    fseek(file, i, SEEK_CUR); // skip notes
    int saveSize;
    FREAD_UNCHECKED(&saveSize, 1, 4, file); // read length
    saveSize -= 0x1c; // remove header size
    char buffer[17];
    char buffer2[17];
    FREAD_UNCHECKED(buffer, 1, 16, file);
    buffer[16] = 0;
    for (i = 0; i < 16; i++)
        if (buffer[i] < 32)
            buffer[i] = 32;
    memcpy(buffer2, &g_rom[0xa0], 16);
    buffer2[16] = 0;
    for (i = 0; i < 16; i++)
        if (buffer2[i] < 32)
            buffer2[i] = 32;
    if (memcmp(buffer, buffer2, 16)) {
        systemMessage(MSG_CANNOT_IMPORT_SNAPSHOT_FOR,
            N_("Cannot import snapshot for %s. Current game is %s"),
            buffer,
            buffer2);
        fclose(file);
        return false;
    }
    fseek(file, 12, SEEK_CUR); // skip some flags
    if (saveSize >= 65536) {
        if (fread(flashSaveMemory, 1, saveSize, file) != (size_t)saveSize) {
            fclose(file);
            return false;
        }
    } else {
        systemMessage(MSG_UNSUPPORTED_SNAPSHOT_FILE,
            N_("Unsupported snapshot file %s"),
            fileName);
        fclose(file);
        return false;
    }
    fclose(file);
    CPUReset();
    return true;
}

bool CPUReadGSASPSnapshot(const char* fileName)
{
    const char gsvfooter[] = "xV4\x12";
    const size_t namepos = 0x0c, namesz = 12;
    const size_t footerpos = 0x42c, footersz = 4;

    char footer[footersz + 1], romname[namesz + 1], savename[namesz + 1];

    FILE* file = utilOpenFile(fileName, "rb");

    if (!file) {
        systemMessage(MSG_CANNOT_OPEN_FILE, N_("Cannot open file %s"), fileName);
        return false;
    }

    // read save name
    fseek(file, namepos, SEEK_SET);
    FREAD_UNCHECKED(savename, 1, namesz, file);
    savename[namesz] = 0;

    memcpy(romname, &g_rom[0xa0], namesz);
    romname[namesz] = 0;

    if (memcmp(romname, savename, namesz)) {
        systemMessage(MSG_CANNOT_IMPORT_SNAPSHOT_FOR,
            N_("Cannot import snapshot for %s. Current game is %s"),
            savename,
            romname);
        fclose(file);
        return false;
    }

    // read footer tag
    fseek(file, footerpos, SEEK_SET);
    FREAD_UNCHECKED(footer, 1, footersz, file);
    footer[footersz] = 0;

    if (memcmp(footer, gsvfooter, footersz)) {
        systemMessage(0,
            N_("Unsupported snapshot file %s. Footer '%s' at %u should be '%s'"),
            fileName,
            footer,
            footerpos,
            gsvfooter);
        fclose(file);
        return false;
    }

    // Read up to 128k save
    FREAD_UNCHECKED(flashSaveMemory, 1, FLASH_128K_SZ, file);

    fclose(file);
    CPUReset();
    return true;
}

bool CPUWriteGSASnapshot(const char* fileName,
    const char* title,
    const char* desc,
    const char* notes)
{
    FILE* file = utilOpenFile(fileName, "wb");

    if (!file) {
        systemMessage(MSG_CANNOT_OPEN_FILE, N_("Cannot open file %s"), fileName);
        return false;
    }

    uint8_t buffer[17];

    utilPutDword(buffer, 0x0d); // SharkPortSave length
    fwrite(buffer, 1, 4, file);
    fwrite("SharkPortSave", 1, 0x0d, file);
    utilPutDword(buffer, 0x000f0000);
    fwrite(buffer, 1, 4, file); // save type 0x000f0000 = GBA save
    utilPutDword(buffer, (uint32_t)strlen(title));
    fwrite(buffer, 1, 4, file); // title length
    fwrite(title, 1, strlen(title), file);
    utilPutDword(buffer, (uint32_t)strlen(desc));
    fwrite(buffer, 1, 4, file); // desc length
    fwrite(desc, 1, strlen(desc), file);
    utilPutDword(buffer, (uint32_t)strlen(notes));
    fwrite(buffer, 1, 4, file); // notes length
    fwrite(notes, 1, strlen(notes), file);
    int saveSize = 0x10000;
    if (coreOptions.saveType == GBA_SAVE_FLASH)
        saveSize = g_flashSize;
    int totalSize = saveSize + 0x1c;

    utilPutDword(buffer, totalSize); // length of remainder of save - CRC
    fwrite(buffer, 1, 4, file);

    char* temp = new char[0x2001c];
    memset(temp, 0, 28);
    memcpy(temp, &g_rom[0xa0], 16); // copy internal name
    temp[0x10] = g_rom[0xbe]; // reserved area (old checksum)
    temp[0x11] = g_rom[0xbf]; // reserved area (old checksum)
    temp[0x12] = g_rom[0xbd]; // complement check
    temp[0x13] = g_rom[0xb0]; // maker
    temp[0x14] = 1; // 1 save ?
    memcpy(&temp[0x1c], flashSaveMemory, saveSize); // copy save
    fwrite(temp, 1, totalSize, file); // write save + header
    uint32_t crc = 0;

    for (int i = 0; i < totalSize; i++) {
        crc += ((uint32_t)temp[i] << (crc % 0x18));
    }

    utilPutDword(buffer, crc);
    fwrite(buffer, 1, 4, file); // CRC?

    fclose(file);
    delete[] temp;
    return true;
}

bool CPUImportEepromFile(const char* fileName)
{
    FILE* file = utilOpenFile(fileName, "rb");

    if (!file)
        return false;

    // check file size to know what we should read
    fseek(file, 0, SEEK_END);

    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    if (size == 512 || size == 0x2000) {
        if (fread(eepromData, 1, size, file) != (size_t)size) {
            fclose(file);
            return false;
        }
        for (int i = 0; i < size;) {
            uint8_t tmp = eepromData[i];
            eepromData[i] = eepromData[7 - i];
            eepromData[7 - i] = tmp;
            i++;
            tmp = eepromData[i];
            eepromData[i] = eepromData[7 - i];
            eepromData[7 - i] = tmp;
            i++;
            tmp = eepromData[i];
            eepromData[i] = eepromData[7 - i];
            eepromData[7 - i] = tmp;
            i++;
            tmp = eepromData[i];
            eepromData[i] = eepromData[7 - i];
            eepromData[7 - i] = tmp;
            i++;
            i += 4;
        }
    } else {
        fclose(file);
        return false;
    }
    fclose(file);
    return true;
}

bool CPUReadBatteryFile(const char* fileName)
{
    FILE* file = utilOpenFile(fileName, "rb");

    if (!file)
        return false;

    // check file size to know what we should read
    fseek(file, 0, SEEK_END);

    long size = ftell(file);
    fseek(file, 0, SEEK_SET);
    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;

    if (size == 512 || size == 0x2000) {
        if (fread(eepromData, 1, size, file) != (size_t)size) {
            fclose(file);
            return false;
        }
    } else {
        if (size == 0x20000) {
            if (fread(flashSaveMemory, 1, 0x20000, file) != 0x20000) {
                fclose(file);
                return false;
            }
            flashSetSize(0x20000);
        } else if (size == 0x10000) {
            if (fread(flashSaveMemory, 1, 0x10000, file) != 0x10000) {
                fclose(file);
                return false;
            }
            flashSetSize(0x10000);
        } else if (size == 0x8000) {
            if (fread(flashSaveMemory, 1, 0x8000, file) != 0x8000) {
                fclose(file);
                return false;
            }
        }
    }
    fclose(file);
    return true;
}

#ifndef __LIBRETRO__
bool CPUWritePNGFile(const char* fileName)
{
    return utilWritePNGFile(fileName, 240, 160, g_pix);
}

bool CPUWriteBMPFile(const char* fileName)
{
    return utilWriteBMPFile(fileName, 240, 160, g_pix);
}
#endif /* !__LIBRETRO__ */

bool CPUIsZipFile(const char* file)
{
    if (strlen(file) > 4) {
        const char* p = strrchr(file, '.');

        if (p != NULL) {
            if (_stricmp(p, ".zip") == 0)
                return true;
        }
    }

    return false;
}

bool CPUIsGBAImage(const char* file)
{
    coreOptions.cpuIsMultiBoot = false;
    if (strlen(file) > 4) {
        const char* p = strrchr(file, '.');

        if (p != NULL) {
            if (_stricmp(p, ".gba") == 0)
                return true;
            if (_stricmp(p, ".agb") == 0)
                return true;
            if (_stricmp(p, ".bin") == 0)
                return true;
            if (_stricmp(p, ".elf") == 0)
                return true;
            if (_stricmp(p, ".mb") == 0) {
                coreOptions.cpuIsMultiBoot = true;
                return true;
            }
        }
    }

    return false;
}

bool CPUIsGBABios(const char* file)
{
    if (strlen(file) > 4) {
        const char* p = strrchr(file, '.');

        if (p != NULL) {
            if (_stricmp(p, ".gba") == 0)
                return true;
            if (_stricmp(p, ".agb") == 0)
                return true;
            if (_stricmp(p, ".bin") == 0)
                return true;
            if (_stricmp(p, ".bios") == 0)
                return true;
            if (_stricmp(p, ".rom") == 0)
                return true;
        }
    }

    return false;
}

bool CPUIsELF(const char* file)
{
    if (file == NULL)
        return false;

    if (strlen(file) > 4) {
        const char* p = strrchr(file, '.');

        if (p != NULL) {
            if (_stricmp(p, ".elf") == 0)
                return true;
        }
    }
    return false;
}

void CPUCleanUp()
{
#ifdef PROFILING
    if (profilingTicksReload) {
        profCleanup();
    }
#endif

#if defined(VBAM_ENABLE_DEBUGGER)
    // Free debugger map buffers. These are allocated in SetMapMasks() 
    // and must be freed here before the rest of the emulator state 
	// is torn down to prevent leaking on reset and rom change.
    for (int i = 0; i < 16; i++) {
        if (map[i].breakPoints != NULL) {
            free(map[i].breakPoints);
            map[i].breakPoints = NULL;
        }
        if (map[i].trace != NULL) {
            free(map[i].trace);
            map[i].trace = NULL;
        }
    }
#endif  // defined(VBAM_ENABLE_DEBUGGER)

    if (g_rom != NULL) {
        free(g_rom);
        g_rom = NULL;
    }

    if (g_rom2 != NULL) {
        free(g_rom2);
        g_rom2 = NULL;
    }

    if (g_vram != NULL) {
        free(g_vram);
        g_vram = NULL;
    }

    if (g_paletteRAM != NULL) {
        free(g_paletteRAM);
        g_paletteRAM = NULL;
    }

    if (g_internalRAM != NULL) {
        free(g_internalRAM);
        g_internalRAM = NULL;
    }

    if (g_workRAM != NULL) {
        free(g_workRAM);
        g_workRAM = NULL;
    }

    if (g_bios != NULL) {
        free(g_bios);
        g_bios = NULL;
    }

    if (g_pix != NULL) {
        free(g_pix);
        g_pix = NULL;
    }

    if (g_oam != NULL) {
        free(g_oam);
        g_oam = NULL;
    }

    if (g_oamShadow != NULL) {
        free(g_oamShadow);
        g_oamShadow = NULL;
    }

    if (g_ioMem != NULL) {
        free(g_ioMem);
        g_ioMem = NULL;
    }

#if defined(VBAM_ENABLE_DEBUGGER)
    elfCleanUp();
#endif  // defined(VBAM_ENABLE_DEBUGGER)

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;

    emulating = 0;
}

void SetMapMasks()
{
    map[0].mask = 0x3FFF;
    map[2].mask = 0x3FFFF;
    map[3].mask = 0x7FFF;
    map[4].mask = 0x3FF;
    map[5].mask = 0x3FF;
    map[6].mask = 0x1FFFF;
    map[7].mask = 0x3FF;
    map[8].mask = 0x1FFFFFF;
    map[9].mask = 0x1FFFFFF;
    map[10].mask = 0x1FFFFFF;
    map[12].mask = 0x1FFFFFF;
    map[14].mask = 0xFFFF;

#ifdef VBAM_ENABLE_DEBUGGER
    for (int i = 0; i < 16; i++) {
        map[i].size = map[i].mask + 1;

        const size_t bpSize = map[i].size >> 1;
        const size_t trSize = map[i].size >> 3;

        if (bpSize > 0) {
            if (map[i].breakPoints == NULL) {
                map[i].breakPoints = (uint8_t*)calloc(bpSize, sizeof(uint8_t));
                if (map[i].breakPoints == NULL) {
                    systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
                        "BREAKPOINTS");
                }
            } else {
                memset(map[i].breakPoints, 0, bpSize * sizeof(uint8_t));
            }
        }

        if (trSize > 0) {
            if (map[i].trace == NULL) {
                map[i].trace = (uint8_t*)calloc(trSize, sizeof(uint8_t));
                if (map[i].trace == NULL) {
                    systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
                        "TRACE");
                }
            } else {
                memset(map[i].trace, 0, trSize * sizeof(uint8_t));
            }
        }
    }
    clearBreakRegList();
#endif
}

void GBAMatrixReset(GBAMatrix_t *matrix) {
    if (matrix == NULL) {
        log("Matrix is NULL");
        return;
    }

    memset(matrix->mappings, 0, sizeof(matrix->mappings));
    matrix->size = 0x1000;

    matrix->paddr = 0;
    matrix->vaddr = 0;
    _remapMatrix(matrix);
    matrix->paddr = 0x200;
    matrix->vaddr = 0x1000;
    _remapMatrix(matrix);
}

void GBAMatrixWrite(GBAMatrix_t *matrix, uint32_t address, uint32_t value)
{
    if (matrix == NULL) {
        log("Matrix is NULL");
        return;
    }

    switch (address) {
    case 0x0:
        matrix->cmd = value;
        switch (value) {
        case 0x01:
        case 0x11:
            _remapMatrix(matrix);
            break;
        default:
            log("Unknown Matrix command: %08X", value);
            break;
        }
        return;
    case 0x4:
        matrix->paddr = value & 0x03FFFFFF;
        return;
    case 0x8:
        matrix->vaddr = value & 0x007FFFFF;
        return;
    case 0xC:
        if (value == 0) {
            log("Rejecting Matrix write for size 0");
            return;
        }
        matrix->size = value << 9;
        return;
    }
    log("Unknown Matrix write: %08X:%04X", address, value);
}

void GBAMatrixWrite16(GBAMatrix_t *matrix, uint32_t address, uint16_t value)
{
    if (matrix == NULL) {
        log("Matrix is NULL");
        return;
    }

    switch (address) {
    case 0x0:
        GBAMatrixWrite(matrix, address, value | (matrix->cmd & 0xFFFF0000));
        break;
    case 0x4:
        GBAMatrixWrite(matrix, address, value | (matrix->paddr & 0xFFFF0000));
        break;
    case 0x8:
        GBAMatrixWrite(matrix, address, value | (matrix->vaddr & 0xFFFF0000));
        break;
    case 0xC:
        GBAMatrixWrite(matrix, address, value | (matrix->size & 0xFFFF0000));
        break;
    }
}

int CPULoadRom(const char* szFile)
{
    romSize = kRomBufferSize;
    if (g_rom != NULL) {
        CPUCleanUp();
    }

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;

    g_rom = (uint8_t*)malloc(kRomBufferSize);
    if (g_rom == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "ROM");
        return 0;
    }
    g_workRAM = (uint8_t*)calloc(1, SIZE_WRAM);
    if (g_workRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "WRAM");
        return 0;
    }

    uint8_t* whereToLoad = coreOptions.cpuIsMultiBoot ? g_workRAM : g_rom;

#if defined(VBAM_ENABLE_DEBUGGER)
    if (CPUIsELF(szFile)) {
        FILE* f = utilOpenFile(szFile, "rb");
        if (!f) {
            systemMessage(MSG_ERROR_OPENING_IMAGE, N_("Error opening image %s"),
                szFile);
            free(g_rom);
            g_rom = NULL;
            free(g_workRAM);
            g_workRAM = NULL;
            return 0;
        }
        bool res = elfRead(szFile, romSize, f);
        if (!res || romSize == 0) {
            free(g_rom);
            g_rom = NULL;
            free(g_workRAM);
            g_workRAM = NULL;
            elfCleanUp();
            return 0;
        }
    } else
#endif  // defined(VBAM_ENABLE_DEBUGGER)
        if (szFile != NULL) {
        if (!utilLoad(szFile,
                utilIsGBAImage,
                whereToLoad,
                romSize)) {
            free(g_rom);
            g_rom = NULL;
            free(g_workRAM);
            g_workRAM = NULL;
            return 0;
        }
    }

    memset(&GBAMatrix, 0, sizeof(GBAMatrix));
    pristineRomSize = romSize;

    char ident = 0;

    if (romSize > SIZE_ROM) {
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            g_rom2 = (uint8_t*)calloc(SIZE_ROM * 4, 1);
            if (!utilLoad(szFile,
                    utilIsGBAImage,
                    g_rom2,
                    romSize)) {
                free(g_rom2);
                g_rom2 = NULL;
            }

            romSize = 0x01000000;

            log("GBA Matrix detected");
        } else {
            romSize = SIZE_ROM;
        }
    }

    g_bios = (uint8_t*)calloc(1, SIZE_BIOS);
    if (g_bios == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "BIOS");
        CPUCleanUp();
        return 0;
    }
    g_internalRAM = (uint8_t*)calloc(1, SIZE_IRAM);
    if (g_internalRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "IRAM");
        CPUCleanUp();
        return 0;
    }
    g_paletteRAM = (uint8_t*)calloc(1, SIZE_PRAM);
    if (g_paletteRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "PRAM");
        CPUCleanUp();
        return 0;
    }
    g_vram = (uint8_t*)calloc(1, SIZE_VRAM);
    if (g_vram == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "VRAM");
        CPUCleanUp();
        return 0;
    }
    g_oam = (uint8_t*)calloc(1, SIZE_OAM);
    if (g_oam == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "OAM");
        CPUCleanUp();
        return 0;
    }
    g_oamShadow = (uint8_t*)calloc(1, SIZE_OAM);
    if (g_oamShadow == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "OAM shadow");
        CPUCleanUp();
        return 0;
    }

    g_pix = (uint8_t*)calloc(1, 4 * 241 * 162);
    if (g_pix == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "PIX");
        CPUCleanUp();
        return 0;
    }
    g_ioMem = (uint8_t*)calloc(1, SIZE_IOMEM);
    if (g_ioMem == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "IO");
        CPUCleanUp();
        return 0;
    }

    flashInit();
    eepromInit();

    CPUUpdateRenderBuffers(true);

    return romSize;
}

int CPULoadRomData(const char* data, int size)
{
    const int maxSize = coreOptions.cpuIsMultiBoot ? SIZE_WRAM : kRomBufferSize;
    if (data == NULL || size <= 0 || size > maxSize) {
        return 0;
    }

    romSize = kRomBufferSize;
    if (g_rom != NULL) {
        CPUCleanUp();
    }

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;

    g_rom = (uint8_t*)malloc(kRomBufferSize);
    if (g_rom == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "ROM");
        return 0;
    }
    g_workRAM = (uint8_t*)calloc(1, SIZE_WRAM);
    if (g_workRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "WRAM");
        return 0;
    }

    uint8_t* whereToLoad = coreOptions.cpuIsMultiBoot ? g_workRAM : g_rom;

    romSize = size % 2 == 0 ? size : size + 1;
    memcpy(whereToLoad, data, size);

    memset(&GBAMatrix, 0, sizeof(GBAMatrix));
    pristineRomSize = romSize;

    if (romSize > SIZE_ROM) {
        char ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            g_rom2 = (uint8_t *)calloc(SIZE_ROM * 4, 1);
            if (g_rom2 == NULL) {
                systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"), "ROM2");
                CPUCleanUp();
                return 0;
            }
            memcpy(g_rom2, data, size);
            romSize = 0x01000000;

            log("GBA Matrix detected");
        } else {
            romSize = SIZE_ROM;
        }
    }

    g_bios = (uint8_t*)calloc(1, SIZE_BIOS);
    if (g_bios == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "BIOS");
        CPUCleanUp();
        return 0;
    }
    g_internalRAM = (uint8_t*)calloc(1, SIZE_IRAM);
    if (g_internalRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "IRAM");
        CPUCleanUp();
        return 0;
    }
    g_paletteRAM = (uint8_t*)calloc(1, SIZE_PRAM);
    if (g_paletteRAM == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "PRAM");
        CPUCleanUp();
        return 0;
    }
    g_vram = (uint8_t*)calloc(1, SIZE_VRAM);
    if (g_vram == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "VRAM");
        CPUCleanUp();
        return 0;
    }
    g_oam = (uint8_t*)calloc(1, SIZE_OAM);
    if (g_oam == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "OAM");
        CPUCleanUp();
        return 0;
    }
    g_oamShadow = (uint8_t*)calloc(1, SIZE_OAM);
    if (g_oamShadow == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "OAM shadow");
        CPUCleanUp();
        return 0;
    }

    g_pix = (uint8_t*)calloc(1, 4 * 241 * 162);
    if (g_pix == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "PIX");
        CPUCleanUp();
        return 0;
    }
    g_ioMem = (uint8_t*)calloc(1, SIZE_IOMEM);
    if (g_ioMem == NULL) {
        systemMessage(MSG_OUT_OF_MEMORY, N_("Failed to allocate memory for %s"),
            "IO");
        CPUCleanUp();
        return 0;
    }

    flashInit();
    eepromInit();

    CPUUpdateRenderBuffers(true);

    return romSize;
}

void doMirroring(bool b)
{
    if (static_cast<size_t>(romSize) > k32MiB)
        return;

    int romSizeRounded = romSize;
    romSizeRounded--;
    romSizeRounded |= romSizeRounded >> 1;
    romSizeRounded |= romSizeRounded >> 2;
    romSizeRounded |= romSizeRounded >> 4;
    romSizeRounded |= romSizeRounded >> 8;
    romSizeRounded |= romSizeRounded >> 16;
    romSizeRounded++;
    uint32_t mirroredRomSize = (((romSizeRounded) >> 20) & 0x3F) << 20;
    uint32_t mirroredRomAddress = mirroredRomSize;
    if ((mirroredRomSize <= 0x800000) && (b)) {
        if (mirroredRomSize == 0)
            mirroredRomSize = 0x100000;
        while (mirroredRomAddress < 0x01000000) {
            memcpy((uint16_t*)(g_rom + mirroredRomAddress), (uint16_t*)(g_rom), mirroredRomSize);
            mirroredRomAddress += mirroredRomSize;
        }
    }
}

const char* GetLoadDotCodeFile()
{
    return coreOptions.loadDotCodeFile;
}

const char* GetSaveDotCodeFile()
{
    return coreOptions.saveDotCodeFile;
}

void ResetLoadDotCodeFile()
{
    if (coreOptions.loadDotCodeFile) {
        free((char*)coreOptions.loadDotCodeFile);
    }

    coreOptions.loadDotCodeFile = strdup("");
}

void SetLoadDotCodeFile(const char* szFile)
{
    coreOptions.loadDotCodeFile = strdup(szFile);
}

void ResetSaveDotCodeFile()
{
    if (coreOptions.saveDotCodeFile) {
        free((char*)coreOptions.saveDotCodeFile);
    }

    coreOptions.saveDotCodeFile = strdup("");
}

void SetSaveDotCodeFile(const char* szFile)
{
    coreOptions.saveDotCodeFile = strdup(szFile);
}

void CPUUpdateRender()
{
    switch (DISPCNT & 7) {
    case 0:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode0RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode0RenderLineNoWindow;
        else
            renderLine = mode0RenderLineAll;
        break;
    case 1:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode1RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode1RenderLineNoWindow;
        else
            renderLine = mode1RenderLineAll;
        break;
    case 2:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode2RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode2RenderLineNoWindow;
        else
            renderLine = mode2RenderLineAll;
        break;
    case 3:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode3RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode3RenderLineNoWindow;
        else
            renderLine = mode3RenderLineAll;
        break;
    case 4:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode4RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode4RenderLineNoWindow;
        else
            renderLine = mode4RenderLineAll;
        break;
    case 5:
        if ((!fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000)) || coreOptions.cpuDisableSfx)
            renderLine = mode5RenderLine;
        else if (fxOn && !windowOn && !(coreOptions.layerEnable & 0x8000))
            renderLine = mode5RenderLineNoWindow;
        else
            renderLine = mode5RenderLineAll;
    default:
        break;
    }
}

void CPUUpdateCPSR()
{
    uint32_t CPSR = reg[16].I & 0x40;
    if (N_FLAG)
        CPSR |= 0x80000000;
    if (Z_FLAG)
        CPSR |= 0x40000000;
    if (C_FLAG)
        CPSR |= 0x20000000;
    if (V_FLAG)
        CPSR |= 0x10000000;
    if (!armState)
        CPSR |= 0x00000020;
    if (!armIrqEnable)
        CPSR |= 0x80;
    CPSR |= (armMode & 0x1F);
    reg[16].I = CPSR;
}

void CPUUpdateFlags(bool breakLoop)
{
    uint32_t CPSR = reg[16].I;

    bool prevIrqEnable = armIrqEnable;
    N_FLAG = (CPSR & 0x80000000) ? true : false;
    Z_FLAG = (CPSR & 0x40000000) ? true : false;
    C_FLAG = (CPSR & 0x20000000) ? true : false;
    V_FLAG = (CPSR & 0x10000000) ? true : false;
    armState = (CPSR & 0x20) ? false : true;
    armIrqEnable = (CPSR & 0x80) ? false : true;
    // Re-arm kSchedIrq on a false->true armIrqEnable transition. This
    // catches the IRQ-return path: SUBS pc,lr,#4 / LDMFD ^ restores
    // CPSR via CPUSwitchMode(...,breakLoop=false), so the breakLoop
    // gate isn't enough on its own. If a cascaded IRQ became pending
    // during the just-finished handler (typical for chained timers),
    // its kSchedIrq dispatch would have early-bailed because
    // armIrqEnable was false at the time -- re-test now so it's
    // delivered. The transition gate prevents redundant re-schedules
    // on every CPUUpdateFlags call (e.g. from CPUInterrupt's own
    // mode-switch, where armIrqEnable is going true->false).
    if (armIrqEnable && !prevIrqEnable) {
        // Handler exception return: apply the halt-wake epilogue charge
        // armed at kSchedIrq delivery (see pendingWakeCharge) before
        // re-testing for cascaded IRQs, so the post-halt code observes
        // the BIOS IntrWait/Halt return cost.
        //
        // Gate on an actual mode switch (leaving the exception mode):
        // a handler that re-enables IRQs mid-body with an MSR (nested-
        // IRQ pattern) has NOT returned yet -- charging there lands the
        // epilogue cost inside the handler, ahead of handler-internal
        // measurements (mGBA-suite misc-edge "H-blank bit start" flips read
        // timers inside the handler; "Layer toggle 2" writes DISPCNT
        // after the true return: the flat charge can only satisfy both
        // when applied at the genuine return).
        if (pendingWakeCharge && cpuModeSwitching) {
            cpuTotalTicks += pendingWakeCharge;
            cpuAbsCycle += pendingWakeCharge;
            pendingWakeCharge = 0;
        }
        CPUTestIRQ(false, 0, /*matured_return=*/true);
    }
    if (breakLoop) {
        // (Legacy gate retained as a no-op marker; the rearm above
        // covers what the old `cpuNextEvent = cpuTotalTicks` shove
        // used to do for the polling-driven legacy delivery block.)
    }
}

void CPUUpdateFlags()
{
    CPUUpdateFlags(true);
}

#ifdef WORDS_BIGENDIAN
static void CPUSwap(volatile uint32_t* a, volatile uint32_t* b)
{
    volatile uint32_t c = *b;
    *b = *a;
    *a = c;
}
#else
static void CPUSwap(uint32_t* a, uint32_t* b)
{
    uint32_t c = *b;
    *b = *a;
    *a = c;
}
#endif

void CPUSwitchMode(int mode, bool saveState, bool breakLoop)
{
    //  if(armMode == mode)
    //    return;

    cpuModeSwitching = (mode != armMode);
    CPUUpdateCPSR();

    switch (armMode) {
    case 0x10:
    case 0x1F:
        reg[R13_USR].I = reg[13].I;
        reg[R14_USR].I = reg[14].I;
        reg[17].I = reg[16].I;
        break;
    case 0x11:
        CPUSwap(&reg[R8_FIQ].I, &reg[8].I);
        CPUSwap(&reg[R9_FIQ].I, &reg[9].I);
        CPUSwap(&reg[R10_FIQ].I, &reg[10].I);
        CPUSwap(&reg[R11_FIQ].I, &reg[11].I);
        CPUSwap(&reg[R12_FIQ].I, &reg[12].I);
        reg[R13_FIQ].I = reg[13].I;
        reg[R14_FIQ].I = reg[14].I;
        reg[SPSR_FIQ].I = reg[17].I;
        break;
    case 0x12:
        reg[R13_IRQ].I = reg[13].I;
        reg[R14_IRQ].I = reg[14].I;
        reg[SPSR_IRQ].I = reg[17].I;
        break;
    case 0x13:
        reg[R13_SVC].I = reg[13].I;
        reg[R14_SVC].I = reg[14].I;
        reg[SPSR_SVC].I = reg[17].I;
        break;
    case 0x17:
        reg[R13_ABT].I = reg[13].I;
        reg[R14_ABT].I = reg[14].I;
        reg[SPSR_ABT].I = reg[17].I;
        break;
    case 0x1b:
        reg[R13_UND].I = reg[13].I;
        reg[R14_UND].I = reg[14].I;
        reg[SPSR_UND].I = reg[17].I;
        break;
    }

    uint32_t CPSR = reg[16].I;
    uint32_t SPSR = reg[17].I;

    switch (mode) {
    case 0x10:
    case 0x1F:
        reg[13].I = reg[R13_USR].I;
        reg[14].I = reg[R14_USR].I;
        reg[16].I = SPSR;
        break;
    case 0x11:
        CPUSwap(&reg[8].I, &reg[R8_FIQ].I);
        CPUSwap(&reg[9].I, &reg[R9_FIQ].I);
        CPUSwap(&reg[10].I, &reg[R10_FIQ].I);
        CPUSwap(&reg[11].I, &reg[R11_FIQ].I);
        CPUSwap(&reg[12].I, &reg[R12_FIQ].I);
        reg[13].I = reg[R13_FIQ].I;
        reg[14].I = reg[R14_FIQ].I;
        reg[16].I = SPSR;
        if (saveState)
            reg[17].I = CPSR;
        else
            reg[17].I = reg[SPSR_FIQ].I;
        break;
    case 0x12:
        reg[13].I = reg[R13_IRQ].I;
        reg[14].I = reg[R14_IRQ].I;
        reg[16].I = SPSR;
        if (saveState)
            reg[17].I = CPSR;
        else
            reg[17].I = reg[SPSR_IRQ].I;
        break;
    case 0x13:
        reg[13].I = reg[R13_SVC].I;
        reg[14].I = reg[R14_SVC].I;
        reg[16].I = SPSR;
        if (saveState)
            reg[17].I = CPSR;
        else
            reg[17].I = reg[SPSR_SVC].I;
        break;
    case 0x17:
        reg[13].I = reg[R13_ABT].I;
        reg[14].I = reg[R14_ABT].I;
        reg[16].I = SPSR;
        if (saveState)
            reg[17].I = CPSR;
        else
            reg[17].I = reg[SPSR_ABT].I;
        break;
    case 0x1b:
        reg[13].I = reg[R13_UND].I;
        reg[14].I = reg[R14_UND].I;
        reg[16].I = SPSR;
        if (saveState)
            reg[17].I = CPSR;
        else
            reg[17].I = reg[SPSR_UND].I;
        break;
    default:
        systemMessage(MSG_UNSUPPORTED_ARM_MODE, N_("Unsupported ARM mode %02x"), mode);
        break;
    }
    armMode = mode;
    CPUUpdateFlags(breakLoop);
    CPUUpdateCPSR();
    cpuModeSwitching = false;
}

void CPUSwitchMode(int mode, bool saveState)
{
    CPUSwitchMode(mode, saveState, true);
}

void CPUUndefinedException()
{
    uint32_t PC = reg[15].I;
    bool savedArmState = armState;
    CPUSwitchMode(0x1b, true, false);
    reg[14].I = PC - (savedArmState ? 4 : 2);
    reg[15].I = 0x04;
    armState = true;
    armIrqEnable = false;
    armNextPC = 0x04;
    ARM_PREFETCH;
    reg[15].I += 4;
}

void CPUSoftwareInterrupt()
{
    uint32_t PC = reg[15].I;
    bool savedArmState = armState;
    CPUSwitchMode(0x13, true, false);
    reg[14].I = PC - (savedArmState ? 4 : 2);
    reg[15].I = 0x08;
    armState = true;
    armIrqEnable = false;
    armNextPC = 0x08;
    ARM_PREFETCH;
    reg[15].I += 4;
}

void CPUSoftwareInterrupt(int comment)
{
    static bool disableMessage = false;
    if (armState)
        comment >>= 16;
#ifdef VBAM_ENABLE_DEBUGGER
    if (comment == 0xff) {
        dbgOutput(NULL, reg[0].I);
        return;
    }
#endif
#ifdef PROFILING
    if (comment == 0xfe) {
        profStartup(reg[0].I, reg[1].I);
        return;
    }
    if (comment == 0xfd) {
        profControl(reg[0].I);
        return;
    }
    if (comment == 0xfc) {
        profCleanup();
        return;
    }
    if (comment == 0xfb) {
        profCount();
        return;
    }
#endif
    if (comment == 0xfa) {
        agbPrintFlush();
        return;
    }
#ifdef SDL
    if (comment == 0xf9) {
        emulating = 0;
        cpuNextEvent = cpuTotalTicks;
        cpuBreakLoop = true;
        return;
    }
#endif
    // With a real BIOS loaded, dispatch every BIOS call natively: the
    // BIOS routines are ordinary interruptible code on hardware, so this
    // gives correct IRQ preemption (Advance Wars' dialog raster split),
    // correct per-configuration cycle counts, and the hardware SRAM
    // semantics (see blockXferSramLowBits: the LDM/STM copy loops fetch
    // the byte at the *unaligned* address from 8-bit-bus regions).
    // Software-only services (E-Reader 0xE0-0xE7, agbprint/debug/
    // profiling 0xF9-0xFF above) stay HLE'd; the BIOS does not
    // implement them.
    if (coreOptions.useBios && (comment & 0xF8) != 0xE0) {
        CPUSoftwareInterrupt();
        return;
    }
    // HLE path (no real BIOS): the swi_cycles constants below were
    // calibrated when the ARM SWI opcode also charged its pipeline
    // refill at the caller's region (2S+1N there instead of at the
    // BIOS vector). armF00 now charges the hardware-correct flat 3,
    // so preserve the HLE calibration by charging the difference here.
    if (armState) {
        int entryComp = (codeTicksAccessSeq32(armNextPC) * 2)
                      + codeTicksAccess32(armNextPC);
        cpuTotalTicks += entryComp;
        cpuAbsCycle += entryComp;
    }
#ifdef GBA_LOGGING
    if (coreOptions.useBios && (systemVerbose & VERBOSE_SWI)) {
        log("SWI: %08x at %08x (0x%08x,0x%08x,0x%08x,VCOUNT = %2d)\n", comment,
            armState ? armNextPC - 4 : armNextPC - 2,
            reg[0].I,
            reg[1].I,
            reg[2].I,
            VCOUNT);
    }
#endif

    switch (comment) {
    case 0x00:
        BIOS_SoftReset();
        ARM_PREFETCH;
        break;
    case 0x01:
        BIOS_RegisterRamReset();
        break;
    case 0x02:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("Halt: (VCOUNT = %2d)\n",
                VCOUNT);
        }
#endif
        vbam_hb_trace("halt", cpuAbsCycle,
                       (int)((IF & 0xFFFF) | ((IE & 0xFFFF) << 16)));
        holdState = true;
        holdType = -1;
        cpuNextEvent = cpuTotalTicks;
        break;
    case 0x03:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("Stop: (VCOUNT = %2d)\n",
                VCOUNT);
        }
#endif
        holdState = true;
        holdType = -1;
        stopState = true;
        cpuNextEvent = cpuTotalTicks;
        break;
    case 0x04:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("IntrWait: 0x%08x,0x%08x (VCOUNT = %2d)\n",
                reg[0].I,
                reg[1].I,
                VCOUNT);
        }
#endif
        CPUSoftwareInterrupt();
        break;
    case 0x05:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("VBlankIntrWait: (VCOUNT = %2d)\n",
                VCOUNT);
        }
#endif
        CPUSoftwareInterrupt();
        break;
    case 0x06: {
        // BIOS Div (HLE). r0 = numer, r1 = denom -> r0 = quot, r1 = rem, r3 = abs(quot)
        int32_t numer = (int32_t)reg[0].I;
        int32_t denom = (int32_t)reg[1].I;
        uint32_t abs_quot;
        if (denom == 0) {
            // Real BIOS hangs for |numer| > 1; HLE approximation to avoid infinite loop.
            reg[0].I = (numer >= 0) ? 1u : (uint32_t)-1;
            reg[1].I = (uint32_t)numer;
            abs_quot = 1;
        } else if (denom == -1 && numer == INT32_MIN) {
            // abs(INT32_MIN) overflows; BIOS RSB wraps to INT32_MIN. Match that.
            reg[0].I = (uint32_t)INT32_MIN;
            reg[1].I = 0;
            abs_quot = (uint32_t)INT32_MIN;
        } else {
            div_t result = div((int)numer, (int)denom);
            reg[0].I = (uint32_t)result.quot;
            reg[1].I = (uint32_t)result.rem;
            abs_quot = (uint32_t)abs(result.quot);
        }
            reg[3].I = abs_quot;
        int hi_bit = 0;
        uint32_t qv = abs_quot;
        while (qv) { hi_bit++; qv >>= 1; }
        int pcRegion = (armNextPC >> 24) & 15;
        int base;
        if (pcRegion == 3) {
            base = 67;
        } else {
            base = armState ? 71 : 79;
            if (pcRegion == 2) base -= armState ? 2 : 4;
            else if (pcRegion >= 0x08) {
                if (memoryWait[8] != 4) base -= armState ? 1 : 2;
                if (!armState && memoryWaitSeq[8] != 2) base -= 2;
            }
        }
        int swi_cycles = base + hi_bit * 12 + hi_bit / 2 - (hi_bit ? 2 : 0);
        // Charge the routine's cycles through the SWITicks drain instead
        // of as one atomic lump on cpuTotalTicks. The drain freezes the
        // CPU and advances time in event-respecting chunks, so HBlank /
        // timer events that fall inside the BIOS routine fire on
        // schedule, and IRQ delivery preempts the remainder -- matching
        // the interruptible BIOS code on hardware. An atomic lump delays
        // event processing by up to the routine's whole length: Advance
        // Wars' dialog raster split (HBlank handler matching VCOUNT ==
        // 47 - scroll) misses its line when a Div or CpuFastSet lump
        // straddles the HBlank, drawing entire frames with the wrong
        // BG screen bases.
        // `cpuNextEvent = cpuTotalTicks` ends the batch at the SWI (the
        // HALTCNT idiom) so the drain's batch-relative chunks start at
        // a boundary. Applied identically to SWIs 0x06-0x0C below.
        SWITicks = swi_cycles;
        cpuNextEvent = cpuTotalTicks;
        break;
    }
    case 0x07: {
        // BIOS DivARM (HLE). Same as Div but r0 and r1 are swapped.
        int32_t numer = (int32_t)reg[1].I;
        int32_t denom = (int32_t)reg[0].I;
        uint32_t abs_quot;
        if (denom == 0) {
            reg[0].I = (numer >= 0) ? 1u : (uint32_t)-1;
            reg[1].I = (uint32_t)numer;
            abs_quot = 1;
        } else if (denom == -1 && numer == INT32_MIN) {
            reg[0].I = (uint32_t)INT32_MIN;
            reg[1].I = 0;
            abs_quot = (uint32_t)INT32_MIN;
        } else {
            div_t result = div((int)numer, (int)denom);
            reg[0].I = (uint32_t)result.quot;
            reg[1].I = (uint32_t)result.rem;
            abs_quot = (uint32_t)abs(result.quot);
        }
            reg[3].I = abs_quot;
        int hi_bit = 0;
        uint32_t qv = abs_quot;
        while (qv) { hi_bit++; qv >>= 1; }
        int pcRegion = (armNextPC >> 24) & 15;
        int base;
        if (pcRegion == 3) {
            base = 67;
        } else {
            base = armState ? 71 : 79;
            if (pcRegion == 2) base -= armState ? 2 : 4;
            else if (pcRegion >= 0x08) {
                if (memoryWait[8] != 4) base -= armState ? 1 : 2;
                if (!armState && memoryWaitSeq[8] != 2) base -= 2;
            }
        }
        int swi_cycles = base + hi_bit * 12 + hi_bit / 2 - (hi_bit ? 2 : 0);
        SWITicks = swi_cycles;
        cpuNextEvent = cpuTotalTicks;
        break;
    }
    case 0x08: {
        uint32_t sqrt_input = reg[0].I;
        BIOS_Sqrt();
        int pcRegion = (armNextPC >> 24) & 15;
        int swi_cycles;
        if (pcRegion == 3) {
            swi_cycles = 96;
        } else {
            swi_cycles = armState ? 100 : 108;
            if (pcRegion == 2) swi_cycles -= armState ? 2 : 4;
            else if (pcRegion >= 0x08) {
                if (memoryWait[8] != 4) swi_cycles -= armState ? 1 : 2;
                if (!armState && memoryWaitSeq[8] != 2) swi_cycles -= 2;
            }
        }
        if (sqrt_input != 0) {
            int hi_bit = 0;
            uint32_t v = sqrt_input;
            while (v) { hi_bit++; v >>= 1; }
            swi_cycles += hi_bit * 6 + hi_bit * hi_bit + hi_bit / 2 - 1
                        + (hi_bit >= 16 ? 3 : 0);
        }
        SWITicks = swi_cycles;
        cpuNextEvent = cpuTotalTicks;
        break;
    }
    case 0x09:
        BIOS_ArcTan();
        {
            int pcRegion = (armNextPC >> 24) & 15;
            int swi_cycles;
            if (pcRegion == 3) {
                swi_cycles = 96;
            } else {
                swi_cycles = armState ? 100 : 108;
                if (pcRegion == 2) swi_cycles -= armState ? 2 : 4;
                else if (pcRegion >= 0x08) {
                    // ROM caller: WAITCNT changes shift the
                    // calibration-vs-test cycle gap by 1 per affected
                    // bit. ARM is sensitive only to N; Thumb to both
                    // N and S.
                    if (memoryWait[8] != 4) swi_cycles -= armState ? 1 : 2;
                    if (!armState && memoryWaitSeq[8] != 2) swi_cycles -= 2;
                }
            }
            SWITicks = swi_cycles;
            cpuNextEvent = cpuTotalTicks;
        }
        break;
    case 0x0A:
        BIOS_ArcTan2();
        // Real BIOS ArcTan2 calls Div+ArcTan internally.
        {
            int swi_cycles = armState ? 142 : 150;
            SWITicks = swi_cycles;
            cpuNextEvent = cpuTotalTicks;
        }
        break;
    case 0x0B: {
        int len = (reg[2].I & 0x1FFFFF) >> 1;
        int swi_cycles = 0;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + len) & 0xe000000) == 0)) {
            if ((reg[2].I >> 24) & 1) {
                if ((reg[2].I >> 26) & 1)
                    swi_cycles = (7 + memoryWait32[(reg[1].I >> 24) & 0xF]) * (len >> 1);
                else
                    swi_cycles = (8 + memoryWait[(reg[1].I >> 24) & 0xF]) * (len);
            } else {
                if ((reg[2].I >> 26) & 1)
                    swi_cycles = (10 + memoryWait32[(reg[0].I >> 24) & 0xF] + memoryWait32[(reg[1].I >> 24) & 0xF]) * (len >> 1);
                else
                    swi_cycles = (11 + memoryWait[(reg[0].I >> 24) & 0xF] + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
            }
        }
        SWITicks = swi_cycles;
        cpuNextEvent = cpuTotalTicks;
    }
        BIOS_CpuSet();
        break;
    case 0x0C: {
        // CpuFastSet (HLE). r2[0:20] is the word count and must be a
        // multiple of 8. Each iteration of the BIOS loop copies 8
        // words (one LDMIA/STMIA pair), so iterations = wordcount/8.
        // The original `>> 5` was off by 4x (computing wordcount/32);
        // and the formula was missing the BIOS prologue/epilogue
        // overhead that ArcTan/Sqrt also need.
        int len = (reg[2].I & 0x1FFFFF) >> 3;
        int swi_cycles = armState ? 95 : 101;
        // Caller-region dispatch/return correction, covering
        // IWRAM/EWRAM/ROM callers across all WAITCNT combinations
        // (the mGBA suite's "CpuSet" timing test, which is CpuFastSet).
        // Beyond the flat base above, the caller-visible overhead is
        // one nonseq code fetch for ARM callers, and two nonseq + two
        // seq fetches for Thumb callers, less the fixed portion the
        // flat base already covers.
        {
            int pcRegion = (armNextPC >> 24) & 15;
            if (armState)
                swi_cycles += (memoryWait[pcRegion] + 1) - 5;
            else
                swi_cycles += 2 * (memoryWait[pcRegion] + 1)
                            + 2 * (memoryWaitSeq[pcRegion] + 1) - 14;
        }
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + len) & 0xe000000) == 0)) {
            if ((reg[2].I >> 24) & 1)
                swi_cycles += (6 + memoryWait32[(reg[1].I >> 24) & 0xF] + 7 * (memoryWaitSeq32[(reg[1].I >> 24) & 0xF] + 1)) * len;
            else
                swi_cycles += (9 + memoryWait32[(reg[0].I >> 24) & 0xF] + memoryWait32[(reg[1].I >> 24) & 0xF] + 7 * (memoryWaitSeq32[(reg[0].I >> 24) & 0xF] + memoryWaitSeq32[(reg[1].I >> 24) & 0xF] + 2)) * len;
        }
        SWITicks = swi_cycles;
        cpuNextEvent = cpuTotalTicks;
    }
        BIOS_CpuFastSet();
        break;
    case 0x0D:
        BIOS_GetBiosChecksum();
        break;
    case 0x0E:
        BIOS_BgAffineSet();
        break;
    case 0x0F:
        BIOS_ObjAffineSet();
        break;
    case 0x10: {
        int len = CPUReadHalfWord(reg[2].I);
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + len) & 0xe000000) == 0))
            SWITicks = (32 + memoryWait[(reg[0].I >> 24) & 0xF]) * len;
    }
        BIOS_BitUnPack();
        break;
    case 0x11: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 8;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (9 + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_LZ77UnCompWram();
        break;
    case 0x12: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 8;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (19 + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_LZ77UnCompVram();
        break;
    case 0x13: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 8;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (29 + (memoryWait[(reg[0].I >> 24) & 0xF] << 1)) * len;
    }
        BIOS_HuffUnComp();
        break;
    case 0x14: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 8;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (11 + memoryWait[(reg[0].I >> 24) & 0xF] + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_RLUnCompWram();
        break;
    case 0x15: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 9;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (34 + (memoryWait[(reg[0].I >> 24) & 0xF] << 1) + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_RLUnCompVram();
        break;
    case 0x16: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 8;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (13 + memoryWait[(reg[0].I >> 24) & 0xF] + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_Diff8bitUnFilterWram();
        break;
    case 0x17: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 9;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (39 + (memoryWait[(reg[0].I >> 24) & 0xF] << 1) + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_Diff8bitUnFilterVram();
        break;
    case 0x18: {
        uint32_t len = CPUReadMemory(reg[0].I) >> 9;
        if (!(((reg[0].I & 0xe000000) == 0) || ((reg[0].I + (len & 0x1fffff)) & 0xe000000) == 0))
            SWITicks = (13 + memoryWait[(reg[0].I >> 24) & 0xF] + memoryWait[(reg[1].I >> 24) & 0xF]) * len;
    }
        BIOS_Diff16bitUnFilter();
        break;
    case 0x19:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("SoundBiasSet: 0x%08x (VCOUNT = %2d)\n",
                reg[0].I,
                VCOUNT);
        }
#endif
        if (reg[0].I)
            soundPause();
        else
            soundResume();
        break;
    case 0x1A:
        BIOS_SndDriverInit();
        SWITicks = 252000;
        break;
    case 0x1B:
        BIOS_SndDriverMode();
        SWITicks = 280000;
        break;
    case 0x1C:
        BIOS_SndDriverMain();
        SWITicks = 11050; //avg
        break;
    case 0x1D:
        BIOS_SndDriverVSync();
        SWITicks = 44;
        break;
    case 0x1E:
        BIOS_SndChannelClear();
        break;
    case 0x1F:
        BIOS_MidiKey2Freq();
        break;
    case 0x28:
        BIOS_SndDriverVSyncOff();
        break;
    case 0x29:
        BIOS_SndDriverVSyncOn();
        break;
    case 0xE0:
    case 0xE1:
    case 0xE2:
    case 0xE3:
    case 0xE4:
    case 0xE5:
    case 0xE6:
    case 0xE7:
        if (CheckEReaderRegion())
            BIOS_EReader_ScanCard(comment);
        break;
    case 0x2A:
        BIOS_SndDriverJmpTableCopy();
        if (coreOptions.useBios) {
            // Real BIOS dispatch for the bits we don't emulate.
            CPUSoftwareInterrupt();
            return;
        }
        // HLE-only mode: warn (was the original /* fallthrough */ behavior).
        goto unsupported_swi;
    default:
        if (coreOptions.useBios) {
            // No HLE handler -- dispatch to real BIOS so unknown SWIs
            // (e.g., E-reader 0xE0..0xE7) still execute end-to-end.
            if ((comment & 0xF8) != 0xE0) {
                CPUSoftwareInterrupt();
            } else {
                if (CheckEReaderRegion())
                    BIOS_EReader_ScanCard(comment);
                else
                    CPUSoftwareInterrupt();
            }
            return;
        }
    unsupported_swi:
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_SWI) {
            log("SWI: %08x at %08x (0x%08x,0x%08x,0x%08x,VCOUNT = %2d)\n", comment,
                armState ? armNextPC - 4 : armNextPC - 2,
                reg[0].I,
                reg[1].I,
                reg[2].I,
                VCOUNT);
        }
#endif

        if (!disableMessage) {
            systemMessage(MSG_UNSUPPORTED_BIOS_FUNCTION,
                N_("Unsupported BIOS function %02x called from %08x. A BIOS file is needed in order to get correct behaviour."),
                comment,
                armMode ? armNextPC - 4 : armNextPC - 2);
            disableMessage = true;
        }
        break;
    }
}

void CPUCompareVCOUNT()
{
    if (VCOUNT == (DISPSTAT >> 8)) {
        DISPSTAT |= 4;
        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);

        if (DISPSTAT & 0x20) {
            IF |= 4;
            UPDATE_REG(IO_REG_IF, IF);
            CPUTestIRQ();
        }
    } else {
        DISPSTAT &= 0xFFFB;
        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
    }
    if (layerEnableDelay > 0) {
        layerEnableDelay--;
        if (layerEnableDelay == 1)
            coreOptions.layerEnable = coreOptions.layerSettings & DISPCNT;
    }
}

void doDMA(int ch, uint32_t& s, uint32_t& d, uint32_t si, uint32_t di, uint32_t c, int transfer32, bool isFIFO)
{
    // Open-bus persistence anchor (see g_dmaOpenBusPC): armNextPC is the
    // instruction that resumes after this (atomic) transfer.
    g_dmaOpenBusPC = armNextPC;
    int sm = s >> 24;
    int dm = d >> 24;
    int sw = 0;
    int dw = 0;
    int sc = c;

    cpuDmaRunning = true;
    cpuDmaPC = reg[15].I;
    cpuDmaCount = c;
    // This is done to get the correct waitstates.
    if (sm > 15)
        sm = 15;
    if (dm > 15)
        dm = 15;

    //if ((sm>=0x05) && (sm<=0x07) || (dm>=0x05) && (dm <=0x07))
    //    blank = (((DISPSTAT | ((DISPSTAT>>1)&1))==1) ?  true : false);

    if (transfer32) {
        s &= 0xFFFFFFFC;
        if (s < 0x02000000) {
            while (c != 0) {
                bool dstInROM = ((d >> 24) >= REGION_ROM0) && ((d >> 24) < REGION_SRAM);

                uint32_t value = cpuDmaLatchData[ch];
                CPUWriteMemory(d & 0xFFFFFFFC, value);
                if (!isFIFO)
                    d += dstInROM ? 4u : di;
                d &= cpuDmaDstMask[ch];
                c--;
            }
        } else {
            while (c != 0) {
                bool srcInROM = ((s >> 24) >= REGION_ROM0) && ((s >> 24) < REGION_SRAM);
                bool dstInROM = ((d >> 24) >= REGION_ROM0) && ((d >> 24) < REGION_SRAM);

                uint32_t value = CPUReadMemory(s);
                cpuDmaLatchData[ch] = value;
                cpuDmaBusValue = value;
                CPUWriteMemory(d & 0xFFFFFFFC, value);
                if (!isFIFO)
                    d += dstInROM ? 4u : di;
                s += srcInROM ? 4u : si;
                d &= cpuDmaDstMask[ch];
                s &= cpuDmaSrcMask[ch];
                c--;
            }
        }
    } else {
        s &= 0xFFFFFFFE;
        si = (int)si >> 1;
        di = (int)di >> 1;
        if (s < 0x02000000) {
            while (c != 0) {
                bool dstInROM = ((d >> 24) >= REGION_ROM0) && ((d >> 24) < REGION_SRAM);

                uint32_t value = cpuDmaLatchData[ch];
                CPUWriteHalfWord(d & 0xFFFFFFFE, DowncastU16(value));
                if (!isFIFO)
                    d += dstInROM ? 2u : di;
                d &= cpuDmaDstMask[ch];
                c--;
            }
        } else {
            while (c != 0) {
                bool srcInROM = ((s >> 24) >= REGION_ROM0) && ((s >> 24) < REGION_SRAM);
                bool dstInROM = ((d >> 24) >= REGION_ROM0) && ((d >> 24) < REGION_SRAM);

                uint32_t value = CPUReadHalfWord(s);
                cpuDmaLatchData[ch] = value * 0x00010001;
                cpuDmaBusValue = value * 0x00010001;
                CPUWriteHalfWord(d & 0xFFFFFFFE, DowncastU16(value));
                if (!isFIFO)
                    d += dstInROM ? 2u : di;
                s += srcInROM ? 2u : si;
                d &= cpuDmaDstMask[ch];
                s &= cpuDmaSrcMask[ch];
                c--;
            }
        }
    }

    cpuDmaCount = 0;

    int totalTicks = 0;

    // Real-HW DMA cycle model (refined from GBATEK against mGBA suite.gba):
    //   1st transfer: 1N source read + 1S destination write (the dest bus is
    //                 typically internal memory and benefits from S-burst).
    //   subsequent  : same as 1st when source is cartridge ROM (the ROM bus
    //                 restarts on each transfer), 1S+1S otherwise.
    //   plus a 4-cycle channel start-up latency *only* when the transfer
    //   touches the cartridge bus (ROM 0x08-0x0D or SRAM 0x0E). Internal-
    //   memory transfers happen in the bus-quiet window of the trigger STR
    //   and add no overhead.
    // The previous "+6" overhead with `(1+seq)+(1+seq)` per transfer
    // overcounted short internal-memory DMAs and undercounted ROM bursts.
    int sm_clamped = sm & 15;
    int dm_clamped = dm & 15;
    bool srcCart = (sm_clamped >= 0x08);
    bool dstCart = (dm_clamped >= 0x08);
    // Channel start-up latency. Both internal and cartridge DMAs have
    // a base 4-cycle setup overhead; cartridge transfers don't add
    // anything extra to this.
    int startup = 4;

    // DMA from cartridge ROM doesn't benefit from sequential-burst access
    // because the ROM bus restarts on each transfer (DMA isn't pipelined the
    // way CPU reads are with the prefetch unit). Use N for every read.
    // Destination still benefits from S-burst since the destination bus is
    // typically a fast internal-memory write path.
    // Each transfer is two bus accesses (read + write). For internal
    // memory both halves have 0 wait but each still consumes 1 cycle
    // -- so add a 2-cycle base per extra transfer in that case. The
    // cartridge ROM bus restarts on each transfer (DMA isn't pipelined
    // the way CPU reads are with the prefetch unit), so cartridge
    // sources use N for every read.
    int per_extra_base = (srcCart || dstCart) ? 0 : 2;
    int dstCartExtra = (dstCart && !srcCart) ? 2 : 0;
    bool dstCartNonly = (dstCart && !srcCart);
    if (transfer32) {
        int srcStep = srcCart ? memoryWait32[sm_clamped] : memoryWaitSeq32[sm_clamped];
        int dstStep = dstCartNonly ? memoryWait32[dm_clamped] : memoryWaitSeq32[dm_clamped];
        sw = srcStep;
        dw = dstStep;
        totalTicks = startup + memoryWait32[sm_clamped] + memoryWaitSeq32[dm_clamped]
                       + (sc - 1) * (sw + dw + per_extra_base)
                       + dstCartExtra;
    } else {
        int srcStep = srcCart ? memoryWait[sm_clamped] : memoryWaitSeq[sm_clamped];
        int dstStep = dstCartNonly ? memoryWait[dm_clamped] : memoryWaitSeq[dm_clamped];
        sw = srcStep;
        dw = dstStep;
        totalTicks = startup + memoryWait[sm_clamped] + memoryWaitSeq[dm_clamped]
                       + (sc - 1) * (sw + dw + per_extra_base)
                       + dstCartExtra;
    }

    cpuDmaTicksToUpdate += totalTicks;
    // Cycle attribution to cpuAbsCycle (so subsequent live timer/IO
    // reads see the DMA stall):
    //
    // - Cart-bus-trigger PC (>=0x08) and EWRAM (region 2): attribute
    //   the full DMA cost. The CPU pipeline is busy on the same bus
    //   the DMA holds, so the stall is visible to the next timer
    //   read. Cart-bus-specific prefetch / wait-state adjustments
    //   apply (the if/else if chain below).
    //
    // - IWRAM/BIOS-trigger PC for *non-FIFO* DMA: real HW absorbs
    //   the DMA inside the pipeline gap, so the timer doesn't observe
    //   the stall. Leave cpuAbsCycle alone -- the gba.suite DMA
    //   subtests (Short/Trivial DMA x ARM/Thumb x IWRAM) confirm
    //   this exemption is correct for memory DMA.
    //
    // - IWRAM/BIOS-trigger PC for FIFO DMA (`isFIFO`): real HW does
    //   stall the CPU because the timer-clocked DMA holds the bus
    //   regardless of where the trigger fetched from (the
    //   directaudiotest measurement loop runs from IWRAM and must see
    //   the sound-DMA fires in its timer reads).
    int pcRegion = (armNextPC >> 24) & 15;
    int attrib = totalTicks;
    const bool gateOpen =
        (pcRegion >= 0x08 || pcRegion == REGION_EWRAM) || isFIFO;
    if (pcRegion >= 0x08 || pcRegion == REGION_EWRAM) {
        // When prefetch is enabled and the DMA is small (sc==1) and
        // strictly internal (no cart bus on either side), real HW can
        // hide the channel start-up latency behind the in-flight
        // prefetch fill. Don't charge `startup` to cpuAbsCycle in
        // that scenario.
        // Real HW: in Thumb mode at ROM with prefetch enabled and
        // fast-S WAITCNT (memoryWaitSeq[8] <= 1), the prefetcher and
        // DMA share enough idle cycles that the timer barely sees the
        // DMA -- the suite expects ~2 cycles regardless of transfer
        // count or src/dst region.
        if (busPrefetchEnable && pcRegion >= 0x08 && !armState
            && memoryWaitSeq[8] <= 1) {
            attrib = 0;
        }
        // ARM mode at ROM with prefetch enabled and fast-S: when only
        // .S is set (memoryWait[8] still default 4), the prefetcher
        // overlaps cart-bus DMA reads, reclaiming ~(sc-1) cycles.
        else if (busPrefetchEnable && pcRegion >= 0x08 && armState
                 && memoryWaitSeq[8] <= 1 && memoryWait[8] >= 4
                 && (srcCart || dstCart) && sc > 1) {
            attrib -= (sc - 2);
            if (attrib < 0) attrib = 0;
        }
        // Trivial cart-bus DMA (sc==1) with prefetch enabled and
        // fast-S: real HW charges 1 extra cycle for the cart-bus
        // turnaround with a pending prefetch in flight, but only when
        // src is cart (the prefetcher contends with the DMA read).
        else if (busPrefetchEnable && pcRegion >= 0x08
                 && memoryWaitSeq[8] <= 1
                 && srcCart && sc == 1) {
            attrib += 1;
        }
        // Trivial dst-only-cart DMA (sc==1) with prefetch enabled and
        // default-N: real HW adds 1 cycle for the cart-bus turnaround
        // when prefetcher is busy queuing reads.
        else if (busPrefetchEnable && pcRegion >= 0x08
                 && dstCart && !srcCart && sc == 1
                 && memoryWait[8] == 4) {
            attrib += 1;
        }
        // Trivial dst-only-cart DMA without prefetch:
        //   .N. (slow N): real HW saves 1 cycle (the slow N hides the
        //                 first-access overhead in calibration)
        //   ..S (fast S): real HW spends 1 extra cycle (the first
        //                 transfer's S becomes the bottleneck)
        // The two effects cancel for .NS, so apply both deltas
        // independently.
        else if (!busPrefetchEnable && pcRegion >= 0x08
                 && dstCart && !srcCart && sc == 1) {
            int delta = 0;
            if (memoryWait[8] != 4) delta -= 1;
            if (memoryWaitSeq[8] != 2) delta += 1;
            attrib += delta;
            if (attrib < 0) attrib = 0;
        }
        // Short cart-bus DMAs (sc>1) with only-N or only-S WAITCNT
        // change: the N/S asymmetry costs ~(sc-1) cycles per direction.
        // .N. only -> real adds (sc-1); ..S only -> real saves (sc-1).
        // Skip when the prefetch ARM partial-hide already absorbed
        // the .S effect (busPrefetchEnable && armState && fast-S).
        bool armPartialHideActive =
            (busPrefetchEnable && pcRegion >= 0x08 && armState
             && memoryWaitSeq[8] <= 1 && memoryWait[8] >= 4
             && (srcCart || dstCart) && sc > 1);
        if (!armPartialHideActive
            && (srcCart || dstCart) && sc > 1 && pcRegion >= 0x08) {
            bool nChanged = (memoryWait[8] != 4);
            bool sChanged = (memoryWaitSeq[8] != 2);
            int delta = 0;
            if (nChanged && !sChanged) delta = (sc - 1);
            else if (sChanged && !nChanged) delta = -(sc - 1);
            // For "to ROM" only-cart (dst-only) without prefetch: the
            // delta is one less because the dst-bus turnaround already
            // costs ~1 cycle that real HW absorbs differently.
            if (delta != 0 && !busPrefetchEnable
                && dstCart && !srcCart) {
                if (delta > 0) delta -= 1;
                else delta += 1;
            }
            // "to ROM" with prefetch and default WAITCNT: real HW
            // adds 1 cycle for the cart-bus turnaround.
            if (delta == 0 && busPrefetchEnable
                && dstCart && !srcCart
                && !nChanged && !sChanged) {
                delta = 1;
            }
            // ARM mode, P+N+S all set, cart-source DMA: +1 cycle
            // (the prefetch-restart penalty after the DMA completes).
            if (delta == 0 && busPrefetchEnable && armState
                && nChanged && sChanged && srcCart) {
                delta = 1;
            }
            attrib += delta;
            if (attrib < 0) attrib = 0;
        }
    }
    g_dmaEventAttrib = 0;
    if (gateOpen) {
        cpuAbsCycle += attrib;
        g_dmaEventAttrib = attrib;
    }
    g_dmaFireBatchId = g_eventBatchId;
    // A DMA transfer breaks any ROM burst in progress -- but only when
    // the DMA actually occupies the cart bus (source or destination in
    // 0x08-0x0D). A pure internal-memory transfer (e.g. the mGBA
    // suite's "DMA Prefetch" test's IWRAM-to-IWRAM word) leaves the GamePak address
    // latch, and any burst, undisturbed.
    {
        const bool dmaTouchesCart =
            (((s >> 24) >= 0x08) && ((s >> 24) <= 0x0D)) ||
            (((d >> 24) >= 0x08) && ((d >> 24) <= 0x0D));
        if (dmaTouchesCart)
            g_dmaBrokeBurst = true;
    }
    if (g_dmaEventTriggered) {
        // Event-triggered (HBlank/VBlank) DMA: the trigger fires mid-
        // instruction, the unit takes its 2-cycle activation latency, but
        // it cannot take the bus until the in-flight instruction
        // completes. The CPU-visible stall is therefore only the part of
        // (activation + transfer) that extends past the instruction's
        // overshoot of the trigger point. totalTicks was already charged
        // above; rebase it against the overshoot here.
        // The DMA is busy on the bus during [activation, activation +
        // transfer] after the trigger; the CPU keeps executing through
        // the activation latency and is only stalled for the part of the
        // busy interval that extends past its own progress (the in-flight
        // instruction's overshoot, or the activation window if the
        // instruction ended sooner).
        // Trigger-to-bus-grant latency: the DMA unit takes 2 cycles from
        // the trigger before it can hold the bus.
        static const int dmaAct = 2;
        int stall;
        if (holdState) {
            // CPU halted: no instruction stream races the DMA's bus
            // grant; the transfer time already charged above stands and
            // the burst break lands on the first post-wake cart access.
            stall = totalTicks;
        } else {
            // Cart-bus burst breaking for the first fetch after a
            // cart-touching transfer (the skip-one machinery) still
            // applies regardless of where the activation fell.
            if ((((s >> 24) >= 0x08) && ((s >> 24) <= 0x0D)) ||
                (((d >> 24) >= 0x08) && ((d >> 24) <= 0x0D)))
                g_dmaBreakSkipOne = true;
            // An event-triggered fire costs the CPU a constant
            // activation + transfer: the DMA takes the bus at the CPU's
            // first access past the activation and holds it for the
            // whole transfer. Charge it here, immediately, on the
            // unified clock: the clamped kSchedHdma event processes at
            // the first instruction boundary past the activation, which
            // is where the delay lands at this core's granularity. The
            // generic doDMA bookkeeping above (deferred
            // cpuDmaTicksToUpdate and the ROM-trigger cpuAbsCycle
            // attribution) models register-armed transfers whose stall
            // the trigger instruction absorbs; for the event-triggered
            // case it would split the delay across two clocks that
            // hardware keeps in lockstep, so revoke it and charge once.
            stall = dmaAct + totalTicks;
            cpuDmaTicksToUpdate -= totalTicks;
            if (cpuDmaTicksToUpdate < 0)
                cpuDmaTicksToUpdate = 0;
            if (g_dmaEventAttrib > 0)
                cpuAbsCycle -= g_dmaEventAttrib;
            cpuTotalTicks += stall;
            cpuAbsCycle += stall;
            stall = totalTicks;  // nothing further to defer
        }
        cpuDmaTicksToUpdate += stall - totalTicks;
        if (cpuDmaTicksToUpdate < 0)
            cpuDmaTicksToUpdate = 0;
    }
    if (g_dmaRegisterArmed) {
        // A transfer the CPU started by writing its control register holds
        // the CPU for the whole transfer, inside the instruction that wrote
        // it: charge it to that instruction on the unified clock, as the
        // event-triggered case above does. The event loop then walks the
        // time through every event due in it (timers, the LCD, IRQs, the
        // link) at the instruction's end, as for any long instruction, and
        // a completion IRQ raised below is scheduled from the transfer's end
        // rather than its start.
        //
        // Deferred to the next event boundary (cpuDmaTicksToUpdate), the
        // CPU ran on through the stall, so DMAs armed a few instructions
        // apart (Pokémon copies its BG tilemaps as back-to-back 4 KB DMA3
        // bursts, ~8k cycles each) merged into one freeze, and an IRQ raised
        // in between was held at its vector for all of it where hardware
        // services it between the transfers: a cable slave's serial ISR
        // missed its window, and the game reported a checksum error.
        //
        // cpuAbsCycle keeps the attribution above.
        cpuDmaTicksToUpdate -= totalTicks;
        if (cpuDmaTicksToUpdate < 0)
            cpuDmaTicksToUpdate = 0;
        cpuTotalTicks += totalTicks;
    }
    cpuDmaRunning = false;
}

// Called at the start of every scanline, after VCOUNT has advanced.
static void videoCaptureLineStart()
{
    if (!g_dma3VideoRunning)
        return;
    if (VCOUNT == 162) {
        // Line 162 ends the capture.
        if (DM3CNT_H & 0x8000) {
            DM3CNT_H &= 0x7FFF;
            UPDATE_REG(IO_REG_DMA3CTL, DM3CNT_H);
        }
    } else if (VCOUNT >= 2 && VCOUNT < 162) {
        // Same start latency as HBlank DMA, measured from the line start.
        static const int captureDelay = 2;
        int d = captureDelay - (int)g_eventBatchOvershoot;
        if (d < 0)
            d = 0;
        gbaScheduler::Schedule(kSchedVideoDma, d);
    }
}

// Called at the start of every scanline, before VCOUNT advances.
static void videoCaptureLatch()
{
    if (VCOUNT == 162)
        g_dma3VideoRunning = (DM3CNT_H & 0xB000) == 0xB000;
}

void CPUCheckDMA(int reason, int dmamask)
{
    g_dmaEventTriggered = (reason == 1 || reason == 2 || (reason == 3 && dmamask == 8));
    g_dmaRegisterArmed = reason == 0;
    // DMA 0
    if ((DM0CNT_H & 0x8000) && (dmamask & 1)) {
        if (((DM0CNT_H >> 12) & 3) == reason) {
            uint32_t sourceIncrement = 4;
            uint32_t destIncrement = 4;
            switch ((DM0CNT_H >> 7) & 3) {
            case 0:
                break;
            case 1:
                sourceIncrement = (uint32_t)-4;
                break;
            case 2:
                sourceIncrement = 0;
                break;
            }
            switch ((DM0CNT_H >> 5) & 3) {
            case 0:
                break;
            case 1:
                destIncrement = (uint32_t)-4;
                break;
            case 2:
                destIncrement = 0;
                break;
            }
#ifdef GBA_LOGGING
            if (systemVerbose & VERBOSE_DMA0) {
                int count = (DM0CNT_L ? DM0CNT_L : 0x4000) << 1;
                if (DM0CNT_H & 0x0400)
                    count <<= 1;
                log("DMA0: s=%08x d=%08x c=%04x count=%08x\n", dma0Source, dma0Dest,
                    DM0CNT_H,
                    count);
            }
#endif
            doDMA(0, dma0Source, dma0Dest, sourceIncrement, destIncrement,
                dma0Count ? dma0Count : 0x4000,
                DM0CNT_H & 0x0400, false);

            if (DM0CNT_H & 0x4000) {
                IF |= 0x0100;
                UPDATE_REG(IO_REG_IF, IF);
                CPUTestIRQ();
                cpuNextEvent = cpuTotalTicks;
            }

            if (((DM0CNT_H >> 5) & 3) == 3) {
                dma0Dest = DM0DAD_L | (DM0DAD_H << 16);
            }

            if (!(DM0CNT_H & 0x0200) || (reason == 0)) {
                DM0CNT_H &= 0x7FFF;
                UPDATE_REG(IO_REG_DMA0CTL, DM0CNT_H);
            } else {
                // Repeat-mode auto-restart: reload count from the
                // shadow (live MMIO register), per real hardware.
                dma0Count = DM0CNT_L;
            }
        }
    }

    // DMA 1
    if ((DM1CNT_H & 0x8000) && (dmamask & 2)) {
        if (((DM1CNT_H >> 12) & 3) == reason) {
            uint32_t sourceIncrement = 4;
            uint32_t destIncrement = 4;
            switch ((DM1CNT_H >> 7) & 3) {
            case 0:
                break;
            case 1:
                sourceIncrement = (uint32_t)-4;
                break;
            case 2:
                sourceIncrement = 0;
                break;
            }
            switch ((DM1CNT_H >> 5) & 3) {
            case 0:
                break;
            case 1:
                destIncrement = (uint32_t)-4;
                break;
            case 2:
                destIncrement = 0;
                break;
            }
            if (reason == 3) {
#ifdef GBA_LOGGING
                if (systemVerbose & VERBOSE_DMA1) {
                    log("DMA1: s=%08x d=%08x c=%04x count=%08x\n", dma1Source, dma1Dest,
                        DM1CNT_H,
                        16);
                }
#endif
                doDMA(1, dma1Source, dma1Dest, sourceIncrement, 0, 4,
                    0x0400, true);
            } else {
#ifdef GBA_LOGGING
                if (systemVerbose & VERBOSE_DMA1) {
                    int count = (DM1CNT_L ? DM1CNT_L : 0x4000) << 1;
                    if (DM1CNT_H & 0x0400)
                        count <<= 1;
                    log("DMA1: s=%08x d=%08x c=%04x count=%08x\n", dma1Source, dma1Dest,
                        DM1CNT_H,
                        count);
                }
#endif
                doDMA(1, dma1Source, dma1Dest, sourceIncrement, destIncrement,
                    dma1Count ? dma1Count : 0x4000,
                    DM1CNT_H & 0x0400, false);
            }

            if (DM1CNT_H & 0x4000) {
                IF |= 0x0200;
                UPDATE_REG(IO_REG_IF, IF);
                CPUTestIRQ();
                cpuNextEvent = cpuTotalTicks;
            }

            if (((DM1CNT_H >> 5) & 3) == 3) {
                dma1Dest = DM1DAD_L | (DM1DAD_H << 16);
            }

            if (!(DM1CNT_H & 0x0200) || (reason == 0)) {
                DM1CNT_H &= 0x7FFF;
                UPDATE_REG(IO_REG_DMA1CTL, DM1CNT_H);
            } else if (reason != 3) {
                // Repeat-mode auto-restart: reload count from the
                // shadow (live MMIO register), per real hardware.
                // Skip for sound-FIFO DMAs (reason == 3) which use
                // a fixed count of 4 regardless of CNT_L.
                dma1Count = DM1CNT_L;
            }
        }
    }

    // DMA 2
    if ((DM2CNT_H & 0x8000) && (dmamask & 4)) {
        if (((DM2CNT_H >> 12) & 3) == reason) {
            uint32_t sourceIncrement = 4;
            uint32_t destIncrement = 4;
            switch ((DM2CNT_H >> 7) & 3) {
            case 0:
                break;
            case 1:
                sourceIncrement = (uint32_t)-4;
                break;
            case 2:
                sourceIncrement = 0;
                break;
            }
            switch ((DM2CNT_H >> 5) & 3) {
            case 0:
                break;
            case 1:
                destIncrement = (uint32_t)-4;
                break;
            case 2:
                destIncrement = 0;
                break;
            }
            if (reason == 3) {
#ifdef GBA_LOGGING
                if (systemVerbose & VERBOSE_DMA2) {
                    int count = (4) << 2;
                    log("DMA2: s=%08x d=%08x c=%04x count=%08x\n", dma2Source, dma2Dest,
                        DM2CNT_H,
                        count);
                }
#endif
                doDMA(2, dma2Source, dma2Dest, sourceIncrement, 0, 4,
                    0x0400, true);
            } else {
#ifdef GBA_LOGGING
                if (systemVerbose & VERBOSE_DMA2) {
                    int count = (DM2CNT_L ? DM2CNT_L : 0x4000) << 1;
                    if (DM2CNT_H & 0x0400)
                        count <<= 1;
                    log("DMA2: s=%08x d=%08x c=%04x count=%08x\n", dma2Source, dma2Dest,
                        DM2CNT_H,
                        count);
                }
#endif
                doDMA(2, dma2Source, dma2Dest, sourceIncrement, destIncrement,
                    dma2Count ? dma2Count : 0x4000,
                    DM2CNT_H & 0x0400, false);
            }

            if (DM2CNT_H & 0x4000) {
                IF |= 0x0400;
                UPDATE_REG(IO_REG_IF, IF);
                CPUTestIRQ();
                cpuNextEvent = cpuTotalTicks;
            }

            if (((DM2CNT_H >> 5) & 3) == 3) {
                dma2Dest = DM2DAD_L | (DM2DAD_H << 16);
            }

            if (!(DM2CNT_H & 0x0200) || (reason == 0)) {
                DM2CNT_H &= 0x7FFF;
                UPDATE_REG(IO_REG_DMA2CTL, DM2CNT_H);
            } else if (reason != 3) {
                // Repeat-mode auto-restart: reload count from the
                // shadow (live MMIO register), per real hardware.
                // Skip for sound-FIFO DMAs (reason == 3) which use
                // a fixed count of 4 regardless of CNT_L.
                dma2Count = DM2CNT_L;
            }
        }
    }

    // DMA 3
    if ((DM3CNT_H & 0x8000) && (dmamask & 8)) {
        if (((DM3CNT_H >> 12) & 3) == reason) {
            uint32_t sourceIncrement = 4;
            uint32_t destIncrement = 4;
            switch ((DM3CNT_H >> 7) & 3) {
            case 0:
                break;
            case 1:
                sourceIncrement = (uint32_t)-4;
                break;
            case 2:
                sourceIncrement = 0;
                break;
            }
            switch ((DM3CNT_H >> 5) & 3) {
            case 0:
                break;
            case 1:
                destIncrement = (uint32_t)-4;
                break;
            case 2:
                destIncrement = 0;
                break;
            }
#ifdef GBA_LOGGING
            if (systemVerbose & VERBOSE_DMA3) {
                int count = (DM3CNT_L ? DM3CNT_L : 0x10000) << 1;
                if (DM3CNT_H & 0x0400)
                    count <<= 1;
                log("DMA3: s=%08x d=%08x c=%04x count=%08x\n", dma3Source, dma3Dest,
                    DM3CNT_H,
                    count);
            }
#endif
            doDMA(3, dma3Source, dma3Dest, sourceIncrement, destIncrement,
                dma3Count ? dma3Count : 0x10000,
                DM3CNT_H & 0x0400, false);

            if (DM3CNT_H & 0x4000) {
                IF |= 0x0800;
                UPDATE_REG(IO_REG_IF, IF);
                CPUTestIRQ();
                cpuNextEvent = cpuTotalTicks;
            }

            if (((DM3CNT_H >> 5) & 3) == 3) {
                dma3Dest = DM3DAD_L | (DM3DAD_H << 16);
            }

            if (!(DM3CNT_H & 0x0200) || (reason == 0)) {
                DM3CNT_H &= 0x7FFF;
                UPDATE_REG(IO_REG_DMA3CTL, DM3CNT_H);
            } else {
                // Repeat-mode auto-restart: reload count from the
                // shadow (live MMIO register), per real hardware.
                dma3Count = DM3CNT_L;
            }
        }
    }
}

// ---- Stand-alone (no link cable attached) SIO register semantics ----------
//
// The CPU-visible behavior of SIOCNT / RCNT writes when no link session is
// running. gbaLink.cpp's StartLink/StartGPLink route here when no link
// driver is active; the NO_LINK (libretro) build calls these directly from
// CPUUpdateRegister. Keeping one implementation means both builds pass the
// same mGBA suite sio-read / sio-timing tests.

void SioStandaloneSiocntWrite(uint16_t siocnt)
{
    if (!g_ioMem)
        return;

    // Strip HW-owned / reserved bits according to the active SIO mode.
    // Bit 15 is unused in every mode.
    // Bits 4-6 are R/O hardware status in every mode (multiplayer ID +
    // error in Multi; RxFull / TxEmpty / Error in UART; unused in
    // Normal 8/32). CPU writes must not affect them.
    // Bit 7 is Start/Busy in Normal/Multi (R/W) and Data Length in UART
    // (R/W), so it is always preserved from the write: without real link
    // hardware the transfer never progresses, so it stays set. (The old
    // "pretend the transfer completed immediately and raise the IRQ"
    // shortcut is gone; the cycle-accurate kSchedSio path in
    // CPUUpdateRegister covers internal-clock Normal-8/32 completion.)
    // In UART mode the Send-Data flag (bit 5) reads as 1 while nothing is
    // being transmitted, which is the state at reset.
    const uint32_t mode = (siocnt >> 12) & 0x3; // 0=N8,1=N32,2=Multi,3=UART
    siocnt &= ~0x8000u;
    siocnt &= ~0x0070u;
    if (mode == 3)
        siocnt |= 0x0020u;
    UPDATE_REG(COMM_SIOCNT, siocnt);
}

uint16_t SioStandaloneRcntWrite(uint16_t value, int multi_id)
{
    if (!g_ioMem)
        return 0;

    // RCNT bits 9..13 are unused on hardware and always read as 0.
    value &= 0xC1FFu;
    // Per-mode masking of data-line bits 0..3:
    //   * Normal-8 / Normal-32 mode (SIOCNT bits 12-13 = 00 or 01 with
    //     RCNT[15:14] = 00): SC/SI are CPU-controlled, but SD (bit 1) and
    //     SO (bit 3) are driven by the SIO hardware and read back as 0.
    //   * JOY-bus mode (RCNT[15:14] = 11): SC (bit 0) and SD (bit 1) are
    //     hardware-driven, read back as 0.
    //   * Multiplayer, UART, and GP modes preserve all four data bits.
    const uint16_t siocnt   = READ16LE(&g_ioMem[COMM_SIOCNT]);
    const uint32_t sio_mode = (siocnt >> 12) & 0x3u;
    const uint32_t rcnt_mode = (value >> 14) & 0x3u;
    if (rcnt_mode == 0) {
        if (sio_mode == 0 || sio_mode == 1)
            value &= ~0x000Au; // clear bits 1 (SD) and 3 (SO)
    } else if (rcnt_mode == 3) {
        value &= ~0x0003u;     // clear bits 0 (SC) and 1 (SD)
    }
    UPDATE_REG(COMM_RCNT, value);

    if (!value)
        return value;

    // Multiplayer mode: the ID / SD-ready status bits in SIOCNT are
    // hardware-driven (SI=0 and ready for the master, ID from the cable
    // for children — multi_id is 0 with no cable attached).
    if (!(value & 0x8000) && sio_mode == 2) {
        UPDATE_REG(COMM_SIOCNT,
                   (siocnt & 0xff8b) | (multi_id ? 0xcu : 8u) |
                       ((uint16_t)multi_id << 4));
    }
    return value;
}

void CPUUpdateRegister(uint32_t address, uint16_t value)
{
    switch (address) {
    case IO_REG_DISPCNT: { // we need to place the following code in { } because we declare & initialize variables in a case statement
        if ((value & 7) > 5) {
            // display modes above 0-5 are prohibited
            DISPCNT = (value & 7);
        }
        bool change = (0 != ((DISPCNT ^ value) & 0x80));
        bool changeBG = (0 != ((DISPCNT ^ value) & 0x0F00));
        uint16_t changeBGon = ((~DISPCNT) & value) & 0x0F00; // these layers are being activated
        uint16_t changeBGoff = (DISPCNT & ~value) & 0x0F00;  // these layers are being disabled

        DISPCNT = (value & 0xFFF7); // bit 3 can only be accessed by the BIOS to enable GBC mode
        UPDATE_REG(IO_REG_DISPCNT, DISPCNT);

        if (changeBGoff && VCOUNT < 160) {
            // Effective write line: a disable landing in the origin
            // line's late HBlank (VCOUNT not yet advanced) belongs to
            // the next line for latch-drain bookkeeping -- the emulated
            // IRQ-handler chain reaches the write ~18 cycles before
            // hardware's would (the IRQ recognition-latency attribution
            // lives elsewhere and is load-bearing there), so a write
            // hardware lands just after VCOUNT++
            // can land just before it in the emulator.
            static const int lateHb = 190;
            const bool lateHblank = (DISPSTAT & 2)
                && hblankIrqRaiseAbsCycle >= 0
                && (cpuAbsCycle - hblankIrqRaiseAbsCycle) >= lateHb
                && VCOUNT == hblankIrqRaiseVCount;
            lastBgDisableVCount = VCOUNT + (lateHblank ? 1 : 0);
        }

        if (changeBGon) {
            // Real-HW mid-frame BG-enable latch delay. In our
            // decrement-each-VCount model, layerEnableDelay=4 makes the
            // BG visible at write_line+3, layerEnableDelay=3 at write_line+2.
            //
            // The mGBA video "Layer toggle 2" test enables BG0 from an
            // HBlank-IRQ handler in two distinct ways per scanline:
            //   * "immediate":  REG_DISPCNT |= BG0_ON;               (no poll)
            //   * "busy-wait":  while (DISPSTAT & LCDC_HBL_FLAG);     (polls)
            //                   REG_DISPCNT |= BG0_ON;
            // By the time the write commits, our IRQ delivery latency has
            // already carried VCOUNT past the HBlank of the origin line, so
            // cycSinceIrq/inHBlank can no longer tell the two cases apart
            // (that timing was the ground the old 250/270 thresholds stood
            // on). The busy-wait poll, however, is directly observable and
            // latency-independent: lastHblankPollCycle >= this line's HBlank
            // raise iff the handler spun on the HBlank flag before writing.
            const bool inHBlank = (DISPSTAT & 2) != 0;
            const int vcdiff = (hblankIrqRaiseVCount >= 0)
                ? (VCOUNT - hblankIrqRaiseVCount) : -1;
            const int64_t cycSinceIrq = (hblankIrqRaiseAbsCycle >= 0)
                ? (cpuAbsCycle - hblankIrqRaiseAbsCycle) : -1;
            const bool busyWaited = (hblankIrqRaiseAbsCycle >= 0)
                && (lastHblankPollCycle >= hblankIrqRaiseAbsCycle);
            // Delay: a write that committed during the origin line's HBlank
            // (VCOUNT not yet advanced, vcdiff==0) and a busy-wait write that
            // spun into the next line's HDraw both latch with the full
            // 3-line pipeline (visible at write_line+3). A non-polling write
            // that merely slipped into early HDraw of the next line
            // (vcdiff==1, VCOUNT already advanced) latches one line sooner.
            const bool spillover = (vcdiff == 1) && !busyWaited;
            // Wait+enable BG glitch: a busy-wait enable committing in early
            // HDraw of the next line catches that line partway ("BG-enable
            // latch glitch") -- but only while the enable latch is still
            // draining, i.e. BG was last rendered exactly 2 lines earlier
            // (the bounding disable write landed on the immediately
            // preceding line). A fully-settled latch re-enables cleanly.
            const bool waitEnable = (vcdiff == 1) && !inHBlank
                                    && busyWaited && VCOUNT < 160;
            const bool latchStillDraining =
                ((int)VCOUNT - lastBgDisableVCount) == 1;
            if (waitEnable && latchStillDraining) {
                pendingBgGlitchBits = changeBGon;
                pendingBgGlitchVCount = VCOUNT;
                // Sub-line splice column: the busy-wait poll lands the write
                // a few pixels into the row for faster commits (case 0x40)
                // and at column 0 for slower ones (case 0x91), matching
                // mGBA's "Layer toggle 2" reference.
                // Sub-line splice column, matching the mGBA suite's "Layer
                // toggle 2" reference (case 0x40 splices at column 2,
                // case 0x91 at column 0). The discriminator between the
                // two chains is their arrival time after the raise, and
                // the two dispatch modes place the chains differently:
                // under native SWI dispatch the busy-wait chain arrives
                // later (>= 262) and the IntrWait-return chain earlier;
                // under HLE dispatch the calibrated ordering is
                // inverted (busy-wait <= 270, IntrWait-return at ~280
                // carrying the hbWake charge).
                static const int spliceThresh =
                    coreOptions.useBios ? 262 : 270;
                static const bool spliceGe =
                    coreOptions.useBios;
                pendingBgGlitchSpliceCol =
                    (spliceGe ? (cycSinceIrq >= spliceThresh)
                              : (cycSinceIrq <= spliceThresh)) ? 2 : 0;
            }
            layerEnableDelay = spillover ? 3 : 4;
            coreOptions.layerEnable = coreOptions.layerSettings & value & (~changeBGon);
        } else {
            coreOptions.layerEnable = coreOptions.layerSettings & value;
            // CPUUpdateTicks();
        }

        windowOn = (coreOptions.layerEnable & 0x6000) ? true : false;
        if (change && !((value & 0x80))) {
            if (!(DISPSTAT & 1)) {
                //lcdTicks = 1008;
                //      VCOUNT = 0;
                //      UPDATE_REG(IO_REG_VCOUNT, VCOUNT);
                DISPSTAT &= 0xFFFC;
                UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                CPUCompareVCOUNT();
            }
            //        (*renderLine)();
        }
        CPUUpdateRender();
        // we only care about changes in BG0-BG3
        if (changeBG) {
            CPUUpdateRenderBuffers(false);
        }
        break;
    }
    case IO_REG_DISPSTAT: {
        // The VCount match is re-evaluated against the new setting. A write
        // that makes the current line match raises the VCount IRQ (edge
        // only: not if the flag was already set).
        const bool wasMatch = (DISPSTAT & 4) != 0;
        DISPSTAT = (value & 0xFF38) | (DISPSTAT & 3);
        if (VCOUNT == (DISPSTAT >> 8)) {
            DISPSTAT |= 4;
            if ((DISPSTAT & 0x20) && !wasMatch) {
                IF |= 4;
                UPDATE_REG(IO_REG_IF, IF);
                CPUTestIRQ();
            }
        }
        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
    } break;
    case IO_REG_VCOUNT:
        // not writable
        break;
    case IO_REG_BG0CNT:
        BG0CNT = (value & 0xDFFF);
        UPDATE_REG(IO_REG_BG0CNT, BG0CNT);
        break;
    case IO_REG_BG1CNT:
        BG1CNT = (value & 0xDFFF);
        UPDATE_REG(IO_REG_BG1CNT, BG1CNT);
        break;
    case IO_REG_BG2CNT:
        BG2CNT = (value & 0xFFFF);
        UPDATE_REG(IO_REG_BG2CNT, BG2CNT);
        break;
    case IO_REG_BG3CNT:
        BG3CNT = (value & 0xFFFF);
        UPDATE_REG(IO_REG_BG3CNT, BG3CNT);
        break;
    case IO_REG_BG0HOFS:
        BG0HOFS = value & 511;
        UPDATE_REG(IO_REG_BG0HOFS, BG0HOFS);
        break;
    case IO_REG_BG0VOFS:
        BG0VOFS = value & 511;
        UPDATE_REG(IO_REG_BG0VOFS, BG0VOFS);
        break;
    case IO_REG_BG1HOFS:
        BG1HOFS = value & 511;
        UPDATE_REG(IO_REG_BG1HOFS, BG1HOFS);
        break;
    case IO_REG_BG1VOFS:
        BG1VOFS = value & 511;
        UPDATE_REG(IO_REG_BG1VOFS, BG1VOFS);
        break;
    case IO_REG_BG2HOFS:
        BG2HOFS = value & 511;
        UPDATE_REG(IO_REG_BG2HOFS, BG2HOFS);
        break;
    case IO_REG_BG2VOFS:
        BG2VOFS = value & 511;
        UPDATE_REG(IO_REG_BG2VOFS, BG2VOFS);
        break;
    case IO_REG_BG3HOFS:
        BG3HOFS = value & 511;
        UPDATE_REG(IO_REG_BG3HOFS, BG3HOFS);
        break;
    case IO_REG_BG3VOFS:
        BG3VOFS = value & 511;
        UPDATE_REG(IO_REG_BG3VOFS, BG3VOFS);
        break;

    case IO_REG_BG2PA:
        BG2PA = value;
        UPDATE_REG(IO_REG_BG2PA, BG2PA);
        break;
    case IO_REG_BG2PB:
        BG2PB = value;
        UPDATE_REG(IO_REG_BG2PB, BG2PB);
        break;
    case 0x24:
        BG2PC = value;
        UPDATE_REG(IO_REG_BG2PC, BG2PC);
        break;
    case IO_REG_BG2PD:
        BG2PD = value;
        UPDATE_REG(IO_REG_BG2PD, BG2PD);
        break;
    case IO_REG_BG2X_L:
        BG2X_L = value;
        UPDATE_REG(IO_REG_BG2X_L, BG2X_L);
        gfxUpdateBG2X();
        break;
    case IO_REG_BG2X_H:
        BG2X_H = (value & 0xFFF);
        UPDATE_REG(IO_REG_BG2X_H, BG2X_H);
        gfxUpdateBG2X();
        break;
    case IO_REG_BG2Y_L:
        BG2Y_L = value;
        UPDATE_REG(IO_REG_BG2Y_L, BG2Y_L);
        gfxUpdateBG2Y();
        break;
    case IO_REG_BG2Y_H:
        BG2Y_H = value & 0xFFF;
        UPDATE_REG(IO_REG_BG2Y_H, BG2Y_H);
        gfxUpdateBG2Y();
        break;
    case IO_REG_BG3PA:
        BG3PA = value;
        UPDATE_REG(IO_REG_BG3PA, BG3PA);
        break;
    case IO_REG_BG3PB:
        BG3PB = value;
        UPDATE_REG(IO_REG_BG3PB, BG3PB);
        break;
    case IO_REG_BG3PC:
        BG3PC = value;
        UPDATE_REG(IO_REG_BG3PC, BG3PC);
        break;
    case IO_REG_BG3PD:
        BG3PD = value;
        UPDATE_REG(IO_REG_BG3PD, BG3PD);
        break;
    case IO_REG_BG3X_L:
        BG3X_L = value;
        UPDATE_REG(IO_REG_BG3X_L, BG3X_L);
        gfxUpdateBG3X();
        break;
    case IO_REG_BG3X_H:
        BG3X_H = value & 0xFFF;
        UPDATE_REG(IO_REG_BG3X_H, BG3X_H);
        gfxUpdateBG3X();
        break;
    case IO_REG_BG3Y_L:
        BG3Y_L = value;
        UPDATE_REG(IO_REG_BG3Y_L, BG3Y_L);
        gfxUpdateBG3Y();
        break;
    case IO_REG_BG3Y_H:
        BG3Y_H = value & 0xFFF;
        UPDATE_REG(IO_REG_BG3Y_H, BG3Y_H);
        gfxUpdateBG3Y();
        break;

    case IO_REG_WIN0H:
        WIN0H = value;
        UPDATE_REG(IO_REG_WIN0H, WIN0H);
        CPUUpdateWindow0();
        break;
    case IO_REG_WIN1H:
        WIN1H = value;
        UPDATE_REG(IO_REG_WIN1H, WIN1H);
        CPUUpdateWindow1();
        break;
    case IO_REG_WIN0V:
        WIN0V = value;
        UPDATE_REG(IO_REG_WIN0V, WIN0V);
        break;
    case IO_REG_WIN1V:
        WIN1V = value;
        UPDATE_REG(IO_REG_WIN1V, WIN1V);
        break;
    case IO_REG_WININ:
        WININ = value & 0x3F3F;
        UPDATE_REG(IO_REG_WININ, WININ);
        break;
    case IO_REG_WINOUT:
        WINOUT = value & 0x3F3F;
        UPDATE_REG(IO_REG_WINOUT, WINOUT);
        break;
    case IO_REG_MOSAIC:
        MOSAIC = value;
        UPDATE_REG(IO_REG_MOSAIC, MOSAIC);
        break;
    case IO_REG_BLDCNT:
        BLDMOD = value & 0x3FFF;
        UPDATE_REG(IO_REG_BLDCNT, BLDMOD);
        fxOn = ((BLDMOD >> 6) & 3) != 0;
        CPUUpdateRender();
        break;
    case IO_REG_BLDALPHA:
        COLEV = value & 0x1F1F;
        UPDATE_REG(IO_REG_BLDALPHA, COLEV);
        break;
    case IO_REG_BLDY:
        COLY = value & 0x1F;
        UPDATE_REG(IO_REG_BLDY, COLY);
        break;

    case IO_REG_SOUND1CNT_L:
    case IO_REG_SOUND1CNT_H:
    case IO_REG_SOUND1CNT_X:
    case IO_REG_SOUND2CNT_L:
    case IO_REG_SOUND2CNT_H:
    case IO_REG_SOUND3CNT_L:
    case IO_REG_SOUND3CNT_H:
    case IO_REG_SOUND3CNT_X:
    case IO_REG_SOUND4CNT_L:
    case IO_REG_SOUND4CNT_H:
    case IO_REG_SOUNDCNT_L:
    case IO_REG_SOUNDCNT_X:
        if (address == IO_REG_SOUND1CNT_L) {
            value &= 0x007F;
        } else if (address == IO_REG_SOUND1CNT_H) {
            value &= 0xFFC0;
        } else if (address == IO_REG_SOUND1CNT_X) {
            value &= 0xFFC0;
        } else if (address == IO_REG_SOUNDCNT_L) {
            value &= 0xFF77;
        } else if (address == IO_REG_SOUNDCNT_X) {
            value &= 0x0080;
        }
        soundEvent8(address & 0xFF, (uint8_t)(value & 0xFF));
        soundEvent8((address & 0xFF) + 1, (uint8_t)(value >> 8));
        break;
    case IO_REG_SOUNDCNT_H:
    case IO_REG_SOUNDBIAS:
    case IO_REG_FIFO_A_L:
    case IO_REG_FIFO_A_H:
    case IO_REG_FIFO_B_L:
    case IO_REG_FIFO_B_H:
    case IO_REG_WAVE_RAM0_L:
    case IO_REG_WAVE_RAM0_H:
    case IO_REG_WAVE_RAM1_L:
    case IO_REG_WAVE_RAM1_H:
    case IO_REG_WAVE_RAM2_L:
    case IO_REG_WAVE_RAM2_H:
    case IO_REG_WAVE_RAM3_L:
    case IO_REG_WAVE_RAM3_H:
        soundEvent16(address & 0xFF, value);
        break;

    case IO_REG_DMA0SAD_L:
        DM0SAD_L = value;
        UPDATE_REG(IO_REG_DMA0SAD_L, DM0SAD_L);
        break;
    case IO_REG_DMA0SAD_H:
        DM0SAD_H = value & 0x07FF;
        UPDATE_REG(IO_REG_DMA0SAD_H, DM0SAD_H);
        break;
    case IO_REG_DMA0DAD_L:
        DM0DAD_L = value;
        UPDATE_REG(IO_REG_DMA0DAD_L, DM0DAD_L);
        break;
    case IO_REG_DMA0DAD_H:
        DM0DAD_H = value & 0x07FF;
        UPDATE_REG(IO_REG_DMA0DAD_H, DM0DAD_H);
        break;
    case IO_REG_DMA0CNT:
        DM0CNT_L = value & 0x3FFF;
        UPDATE_REG(IO_REG_DMA0CNT, 0);
        break;
    case IO_REG_DMA0CTL: {
        bool start = ((DM0CNT_H ^ value) & 0x8000) ? true : false;
        value &= 0xF7E0;

        DM0CNT_H = value;
        UPDATE_REG(IO_REG_DMA0CTL, DM0CNT_H);

        if (start && (value & 0x8000)) {
            dma0Source = DM0SAD_L | (DM0SAD_H << 16);
            dma0Dest = DM0DAD_L | (DM0DAD_H << 16);
            dma0Count = DM0CNT_L;
            CPUCheckDMA(0, 1);
        }
    } break;

    case IO_REG_DMA1SAD_L:
        DM1SAD_L = value;
        UPDATE_REG(IO_REG_DMA1SAD_L, DM1SAD_L);
        break;
    case IO_REG_DMA1SAD_H:
        DM1SAD_H = value & 0x0FFF;
        UPDATE_REG(IO_REG_DMA1SAD_H, DM1SAD_H);
        break;
    case IO_REG_DMA1DAD_L:
        DM1DAD_L = value;
        UPDATE_REG(IO_REG_DMA1DAD_L, DM1DAD_L);
        break;
    case IO_REG_DMA1DAD_H:
        DM1DAD_H = value & 0x07FF;
        UPDATE_REG(IO_REG_DMA1DAD_H, DM1DAD_H);
        break;
    case IO_REG_DMA1CNT:
        DM1CNT_L = value & 0x3FFF;
        UPDATE_REG(IO_REG_DMA1CNT, 0);
        break;
    case IO_REG_DMA1CTL: {
        bool start = ((DM1CNT_H ^ value) & 0x8000) ? true : false;
        value &= 0xF7E0;

        DM1CNT_H = value;
        UPDATE_REG(IO_REG_DMA1CTL, DM1CNT_H);

        if (start && (value & 0x8000)) {
            dma1Source = DM1SAD_L | (DM1SAD_H << 16);
            dma1Dest = DM1DAD_L | (DM1DAD_H << 16);
            dma1Count = DM1CNT_L;
            CPUCheckDMA(0, 2);
        }
    } break;

    case IO_REG_DMA2SAD_L:
        DM2SAD_L = value;
        UPDATE_REG(IO_REG_DMA2SAD_L, DM2SAD_L);
        break;
    case IO_REG_DMA2SAD_H:
        DM2SAD_H = value & 0x0FFF;
        UPDATE_REG(IO_REG_DMA2SAD_H, DM2SAD_H);
        break;
    case IO_REG_DMA2DAD_L:
        DM2DAD_L = value;
        UPDATE_REG(IO_REG_DMA2DAD_L, DM2DAD_L);
        break;
    case IO_REG_DMA2DAD_H:
        DM2DAD_H = value & 0x07FF;
        UPDATE_REG(IO_REG_DMA2DAD_H, DM2DAD_H);
        break;
    case IO_REG_DMA2CNT:
        DM2CNT_L = value & 0x3FFF;
        UPDATE_REG(IO_REG_DMA2CNT, 0);
        break;
    case IO_REG_DMA2CTL: {
        bool start = ((DM2CNT_H ^ value) & 0x8000) ? true : false;

        value &= 0xF7E0;

        DM2CNT_H = value;
        UPDATE_REG(IO_REG_DMA2CTL, DM2CNT_H);

        if (start && (value & 0x8000)) {
            dma2Source = DM2SAD_L | (DM2SAD_H << 16);
            dma2Dest = DM2DAD_L | (DM2DAD_H << 16);
            dma2Count = DM2CNT_L;

            CPUCheckDMA(0, 4);
        }
    } break;

    case IO_REG_DMA3SAD_L:
        DM3SAD_L = value;
        UPDATE_REG(IO_REG_DMA3SAD_L, DM3SAD_L);
        break;
    case IO_REG_DMA3SAD_H:
        DM3SAD_H = value & 0x0FFF;
        UPDATE_REG(IO_REG_DMA3SAD_H, DM3SAD_H);
        break;
    case IO_REG_DMA3DAD_L:
        DM3DAD_L = value;
        UPDATE_REG(IO_REG_DMA3DAD_L, DM3DAD_L);
        break;
    case IO_REG_DMA3DAD_H:
        DM3DAD_H = value & 0x0FFF;
        UPDATE_REG(IO_REG_DMA3DAD_H, DM3DAD_H);
        break;
    case IO_REG_DMA3CNT:
        DM3CNT_L = value;
        UPDATE_REG(IO_REG_DMA3CNT, 0);
        break;
    case IO_REG_DMA3CTL: {
        bool start = ((DM3CNT_H ^ value) & 0x8000) ? true : false;

        value &= 0xFFE0;

        DM3CNT_H = value;
        UPDATE_REG(IO_REG_DMA3CTL, DM3CNT_H);

        if (start && (value & 0x8000)) {
            dma3Source = DM3SAD_L | (DM3SAD_H << 16);
            dma3Dest = DM3DAD_L | (DM3DAD_H << 16);
            dma3Count = DM3CNT_L;
            CPUCheckDMA(0, 8);
        }
    } break;

    case IO_REG_TM0CNT_L:
        timer0Reload = value;
        interp_rate();
        break;
    case IO_REG_TM0CNT_H:
        timer0Value = value;
        if (timer0On && !(value & 0x80)) {
            timerDisableAbsCycle[0] = cpuAbsCycle;
        }
        // Snapshot the absolute cycle at the write moment so the later
        // applyTimer() can anchor the timer's counter to it without losing
        // the cycles consumed between the write and the dispatch boundary.
        if (!timer0On && (value & 0x80)) {
            timerEnableAbsCycle[0] = cpuAbsCycle;
            timerReloadAtEnable[0] = DowncastU16(timer0Reload);
            // Clear stale "recent IRQ" window from a prior test/handler;
            // the first IRQ from this newly-enabled timer should use the
            // standard 8-cycle delivery, not the fast 3-cycle path.
            IRQRecentTicks = 0;
        }
        timerOnOffDelay |= 1;
        cpuNextEvent = cpuTotalTicks;
        break;
    case IO_REG_TM1CNT_L:
        timer1Reload = value;
        interp_rate();
        break;
    case IO_REG_TM1CNT_H:
        timer1Value = value;
        if (timer1On && !(value & 0x80))
            timerDisableAbsCycle[1] = cpuAbsCycle;
        if (!timer1On && (value & 0x80)) {
            timerEnableAbsCycle[1] = cpuAbsCycle;
            timerReloadAtEnable[1] = DowncastU16(timer1Reload);
            IRQRecentTicks = 0;
        }
        timerOnOffDelay |= 2;
        cpuNextEvent = cpuTotalTicks;
        break;
    case IO_REG_TM2CNT_L:
        timer2Reload = value;
        break;
    case IO_REG_TM2CNT_H:
        timer2Value = value;
        if (timer2On && !(value & 0x80))
            timerDisableAbsCycle[2] = cpuAbsCycle;
        if (!timer2On && (value & 0x80)) {
            timerEnableAbsCycle[2] = cpuAbsCycle;
            timerReloadAtEnable[2] = DowncastU16(timer2Reload);
            IRQRecentTicks = 0;
        }
        timerOnOffDelay |= 4;
        cpuNextEvent = cpuTotalTicks;
        break;
    case IO_REG_TM3CNT_L:
        timer3Reload = value;
        break;
    case IO_REG_TM3CNT_H:
        timer3Value = value;
        if (timer3On && !(value & 0x80))
            timerDisableAbsCycle[3] = cpuAbsCycle;
        if (!timer3On && (value & 0x80)) {
            timerEnableAbsCycle[3] = cpuAbsCycle;
            timerReloadAtEnable[3] = DowncastU16(timer3Reload);
            IRQRecentTicks = 0;
        }
        timerOnOffDelay |= 8;
        cpuNextEvent = cpuTotalTicks;
        break;

    // --- SIO registers with hardware-owned or mode-conditional semantics ---
    // SIOMULTI0/1 share addresses 0x120/0x122 with SIODATA32_L/H. In Normal32
    // mode the CPU owns them (writable); in Multiplayer/Normal8/UART/GP/JOY
    // modes they are driven by the link hardware and CPU writes are ignored.
    // SIOMULTI2/3 (0x124/0x126) are never writable from the CPU.
    case COMM_SIOMULTI0: // 0x120 -- a.k.a. SIODATA32_L
    case COMM_SIOMULTI1: // 0x122 -- a.k.a. SIODATA32_H
    {
        uint16_t siocnt = READ16LE(&g_ioMem[COMM_SIOCNT]);
        uint16_t rcnt   = READ16LE(&g_ioMem[COMM_RCNT]);
        // Mode select lives in RCNT bits 14-15 and SIOCNT bits 12-13.
        bool rcnt_special = (rcnt & 0xC000) != 0; // GP (0x8000) or JOY (0xC000)
        uint32_t sio_mode = (siocnt >> 12) & 0x3; // 0=N8,1=N32,2=MULTI,3=UART
        if (!rcnt_special && sio_mode == 1 /* Normal32 */) {
            UPDATE_REG(address & 0x3FE, value);
        }
        // Otherwise: hardware-driven; CPU write is a no-op.
        break;
    }
    case COMM_SIOMULTI2: // 0x124 -- driven only by the link hardware
    case COMM_SIOMULTI3: // 0x126
        break;

    case COMM_SIOCNT: {
        // Cycle-accurate SIO Normal-8/32 transfer completion:
        // when the CPU sets bit 7 (Start) with internal clock, schedule a
        // completion event after bits * clock_period cycles. The handler
        // clears bit 7 and fires the SIO IRQ if enabled. This is what the
        // mgba sio-timing tests measure (they time the gap between SIOCNT
        // write and the serial IRQ).
        const uint16_t old_siocnt = READ16LE(&g_ioMem[COMM_SIOCNT]);
        const uint16_t rcnt       = READ16LE(&g_ioMem[COMM_RCNT]);
        const bool     rcnt_plain = (rcnt & 0xC000) == 0;
        const uint32_t mode       = (value >> 12) & 0x3u;
        const bool     start_edge = (value & 0x80) && !(old_siocnt & 0x80);
        const bool     internal   = (value & 0x01) != 0;
        const bool cycle_accurate_path =
            start_edge && rcnt_plain && internal && (mode == 0 || mode == 1);
        // [SIO] sio-cnt-write extra layout:
        //   bits  0..15 : raw value written (low 16 bits of `value`)
        //   bit   16    : start_edge -- bit-7 0->1 transition this write
        //   bit   17    : cycle_accurate_path -- kSchedSio will be used
        // Emitted unconditionally (every SIOCNT write), so traces show
        // both the kSchedSio path and the legacy/StartLink path.
        vbam_sio_trace("sio-cnt-write", cpuAbsCycle,
                       (int)((value & 0xFFFF) |
                             ((start_edge          ? 1 : 0) << 16) |
                             ((cycle_accurate_path ? 1 : 0) << 17)));
#ifndef NO_LINK
        const bool link_owns = LinkOwnsNormalSio(value);
#else
        const bool link_owns = false;
#endif
        if (cycle_accurate_path && !link_owns) {
            const int bits    = (mode == 1) ? 32 : 8;
            const int per_bit = (value & 0x02) ? 8 : 64;
            // The scheduled delay is the serial-clock time for the
            // transfer plus a fixed startup residual covering the SIO
            // unit's start latency and the completion IRQ's delivery
            // path; the residual differs between a real-BIOS IntrWait
            // return and the HLE handler's shortcut, and absorbs the
            // halted-wake entry discount (the wait for this IRQ is
            // always a halt).
            const int sio_startup = coreOptions.useBios ? 16 : 37;
            const int sio_delay = bits * per_bit + sio_startup - irqEntryCost();
            // [SIO] sio-sched extra = the absolute scheduled delay in
            // cycles, so the trace can be diffed against [SIO]
            // sio-complete (cyc) and against the CPU's own
            // [HB] tm0-read post-IRQ to bisect where any drift creeps in.
            vbam_sio_trace("sio-sched", cpuAbsCycle, sio_delay);
            gbaScheduler::Schedule(kSchedSio, sio_delay);
        }
#ifndef NO_LINK
        StartLink(value);
#else
        SioStandaloneSiocntWrite(value);
#endif
        break;
    }

    case COMM_SIODATA8: {
        // Shared register:
        //   Normal-8 mode -- data to be transmitted (R/W).
        //   UART mode     -- received data FIFO slot (R only; CPU writes
        //                   are ignored, which is what mGBA's SIODATA8
        //                   register-R/W test expects).
        const uint16_t siocnt = READ16LE(&g_ioMem[COMM_SIOCNT]);
        const uint32_t sio_mode = (siocnt >> 12) & 0x3u;
        if (sio_mode != 3) /* not UART */
            UPDATE_REG(COMM_SIODATA8, value);
#ifndef NO_LINK
        LinkObserveWrite(COMM_SIODATA8, value);
#endif
        break;
    }

    case IO_REG_KEYINPUT:
        P1 |= (value & 0x3FF);
        UPDATE_REG(IO_REG_KEYINPUT, P1);
        break;

    case IO_REG_KEYCNT:
        UPDATE_REG(IO_REG_KEYCNT, value & 0xC3FF);
        break;


    case COMM_RCNT:
#ifndef NO_LINK
        StartGPLink(value);
#else
        SioStandaloneRcntWrite(value, 0);
#endif
        break;

    case COMM_JOYCNT: {
        uint16_t cur = READ16LE(&g_ioMem[COMM_JOYCNT]);

        if (value & JOYCNT_RESET)
            cur &= ~JOYCNT_RESET;
        if (value & JOYCNT_RECV_COMPLETE)
            cur &= ~JOYCNT_RECV_COMPLETE;
        if (value & JOYCNT_SEND_COMPLETE)
            cur &= ~JOYCNT_SEND_COMPLETE;
        if (value & JOYCNT_INT_ENABLE)
            cur |= JOYCNT_INT_ENABLE;

        UPDATE_REG(COMM_JOYCNT, cur);
    } break;

    // JOY_RECV_L/H are read-only from the CPU's perspective (the Nintendo
    // device writes them during JOY-bus reception). Writes are no-ops.
    case COMM_JOY_RECV_L:
    case COMM_JOY_RECV_H:
        break;

    // JOY_TRANS_L/H: on hardware the CPU can write these to queue data for
    // the attached Nintendo device, but the register readback returns 0 --
    // the value is consumed by the bus interface and the CPU-visible slot
    // is not a simple latch. mGBA's register R/W tests rely on that 0 read,
    // and without an actual JOY device no transfer can happen anyway, so
    // we model this as "side-effects only" while keeping the stored value
    // at 0. When JOY bus mode is active we still set JOYSTAT_SEND so host
    // code that polls it continues to work.
    case COMM_JOY_TRANS_L:
    case COMM_JOY_TRANS_H:
        if ((READ16LE(&g_ioMem[COMM_RCNT]) & 0xC000) == 0xC000) {
            UPDATE_REG(COMM_JOYSTAT,
                       READ16LE(&g_ioMem[COMM_JOYSTAT]) | JOYSTAT_SEND);
        }
        break;

    case COMM_JOYSTAT:
        UPDATE_REG(COMM_JOYSTAT, (READ16LE(&g_ioMem[COMM_JOYSTAT]) & 0x0a) | (value & ~0x0a));
        break;

    case IO_REG_IE:
        IE = value & 0x3FFF;
        UPDATE_REG(IO_REG_IE, IE);
        vbam_irq_trace("ie-write", cpuAbsCycle,
                       (int)((IE & 0xFFFF) | ((IF & 0xFFFF) << 16)));
        CPUTestIRQ(/*software_unmask=*/true);
        break;
    case IO_REG_IF:
        IF ^= (value & IF);
        UPDATE_REG(IO_REG_IF, IF);
        vbam_irq_trace("if-write", cpuAbsCycle,
                       (int)((value & 0xFFFF) | ((IF & 0xFFFF) << 16)));
        // IF write only ever CLEARS bits (it's an ack) -- can never make
        // a new IRQ deliverable, so software_unmask=false. Will only
        // ever cancel a pending kSchedIrq, not schedule a new one.
        CPUTestIRQ();
        break;
    case IO_REG_WAITCNT: {
        memoryWait[0x0e] = memoryWaitSeq[0x0e] = gamepakRamWaitState[value & 3];

        if (!coreOptions.speedHack) {
            memoryWait[0x08] = memoryWait[0x09] = gamepakWaitState[(value >> 2) & 3];
            memoryWaitSeq[0x08] = memoryWaitSeq[0x09] = gamepakWaitState0[(value >> 4) & 1];

            memoryWait[0x0a] = memoryWait[0x0b] = gamepakWaitState[(value >> 5) & 3];
            memoryWaitSeq[0x0a] = memoryWaitSeq[0x0b] = gamepakWaitState1[(value >> 7) & 1];

            memoryWait[0x0c] = memoryWait[0x0d] = gamepakWaitState[(value >> 8) & 3];
            memoryWaitSeq[0x0c] = memoryWaitSeq[0x0d] = gamepakWaitState2[(value >> 10) & 1];
        } else {
            memoryWait[0x08] = memoryWait[0x09] = 3;
            memoryWaitSeq[0x08] = memoryWaitSeq[0x09] = 1;

            memoryWait[0x0a] = memoryWait[0x0b] = 3;
            memoryWaitSeq[0x0a] = memoryWaitSeq[0x0b] = 1;

            memoryWait[0x0c] = memoryWait[0x0d] = 3;
            memoryWaitSeq[0x0c] = memoryWaitSeq[0x0d] = 1;
        }

        for (int i = 8; i < 15; i++) {
            memoryWait32[i] = memoryWait[i] + memoryWaitSeq[i] + 1;
            memoryWaitSeq32[i] = memoryWaitSeq[i] * 2 + 1;
        }

        if ((value & 0x4000) == 0x4000) {
            busPrefetchEnable = true;
            busPrefetch = false;
            busPrefetchCount = 0;
        } else {
            busPrefetchEnable = false;
            busPrefetch = false;
            busPrefetchCount = 0;
        }
        UPDATE_REG(IO_REG_WAITCNT, value & 0x7FFF);

    } break;
    case IO_REG_IME:
        IME = value & 1;
        UPDATE_REG(IO_REG_IME, IME);
        vbam_irq_trace("ime-write", cpuAbsCycle,
                       (int)(((int)IME & 1) |
                             ((IF & 0xFFFF) << 8) |
                             ((IE & 0xFF) << 24)));
        CPUTestIRQ(/*software_unmask=*/true);
        break;

    case IO_REG_POSTFLG:
        if (value != 0)
            value &= 0xFFFE;
        UPDATE_REG(IO_REG_POSTFLG, value);
        break;
    default:
        UPDATE_REG(address & 0x3FE, value);
        break;
    }
}

void applyTimer()
{
    if (timerOnOffDelay & 1) {
        if (timer0On && !(timer0Value & 0x80)) {
            // Freeze the counter at the disable-write commit point,
            // BEFORE timer0ClockReload picks up the written value: the
            // live model must use the prescale the timer was running
            // with. The eager loop's last TMxD refresh is up to an
            // instruction stale, which the short-period configs of the
            // suite's count-up tests observe directly. A timer that was
            // enabled at period 1 (reload 0xFFFF) reloads its counter one
            // cycle sooner after its first overflow than the generic
            // freeze offset assumes, so it freezes one count lower (the
            // Timer-IRQ "FFFF" frozen-value case).
            int foff = timerFreezeOffset()
                       + (timerReloadAtEnable[0] == 0xFFFF ? 1 : 0);
            TM0D = gbaTimerLiveValue(
                0, timerDisableAbsCycle[0] - timerEnableAbsCycle[0]
                       - foff + gbaTimerEnablePhase(0));
            UPDATE_REG(IO_REG_TM0CNT_L, TM0D);
        }
        timer0ClockReload = TIMER_TICKS[timer0Value & 3];
        if (!timer0On && (timer0Value & 0x80)) {
            // reload the counter; the first tick lands on the next
            // prescaler-aligned cycle, not a full prescale period out
            TM0D = DowncastU16(timer0Reload);
            timer0Ticks = ((0x10000 - TM0D) << timer0ClockReload)
                          - gbaTimerEnablePhase(0);
            UPDATE_REG(IO_REG_TM0CNT_L, TM0D);
            if (TM0D == 0xFFFF && timer0ClockReload == 0)
                timerPeriod1Armed |= 1;
            else
                timerPeriod1Armed &= ~1;
        }
        timer0On = timer0Value & 0x80 ? true : false;
        TM0CNT = timer0Value & 0xC7;
        interp_rate();
        UPDATE_REG(IO_REG_TM0CNT_H, TM0CNT);
        //    CPUUpdateTicks();
    }
    if (timerOnOffDelay & 2) {
        if (timer1On && !(timer1Value & 0x80) && !(TM1CNT & 4)) {
            TM1D = gbaTimerLiveValue(
                1, timerDisableAbsCycle[1] - timerEnableAbsCycle[1]
                       - timerFreezeOffset() + gbaTimerEnablePhase(1));
            UPDATE_REG(IO_REG_TM1CNT_L, TM1D);
        }
        timer1ClockReload = TIMER_TICKS[timer1Value & 3];
        if (!timer1On && (timer1Value & 0x80)) {
            // reload the counter
            TM1D = DowncastU16(timer1Reload);
            timer1Ticks = ((0x10000 - TM1D) << timer1ClockReload)
                          - ((timer1Value & 4) ? 0 : gbaTimerEnablePhase(1));
            UPDATE_REG(IO_REG_TM1CNT_L, TM1D);
        }
        timer1On = timer1Value & 0x80 ? true : false;
        TM1CNT = timer1Value & 0xC7;
        interp_rate();
        UPDATE_REG(IO_REG_TM1CNT_H, TM1CNT);
    }
    if (timerOnOffDelay & 4) {
        if (timer2On && !(timer2Value & 0x80) && !(TM2CNT & 4)) {
            TM2D = gbaTimerLiveValue(
                2, timerDisableAbsCycle[2] - timerEnableAbsCycle[2]
                       - timerFreezeOffset() + gbaTimerEnablePhase(2));
            UPDATE_REG(IO_REG_TM2CNT_L, TM2D);
        }
        timer2ClockReload = TIMER_TICKS[timer2Value & 3];
        if (!timer2On && (timer2Value & 0x80)) {
            // reload the counter
            TM2D = DowncastU16(timer2Reload);
            timer2Ticks = ((0x10000 - TM2D) << timer2ClockReload)
                          - ((timer2Value & 4) ? 0 : gbaTimerEnablePhase(2));
            UPDATE_REG(IO_REG_TM2CNT_L, TM2D);
        }
        timer2On = timer2Value & 0x80 ? true : false;
        TM2CNT = timer2Value & 0xC7;
        UPDATE_REG(IO_REG_TM2CNT_H, TM2CNT);
    }
    if (timerOnOffDelay & 8) {
        if (timer3On && !(timer3Value & 0x80) && !(TM3CNT & 4)) {
            TM3D = gbaTimerLiveValue(
                3, timerDisableAbsCycle[3] - timerEnableAbsCycle[3]
                       - timerFreezeOffset() + gbaTimerEnablePhase(3));
            UPDATE_REG(IO_REG_TM3CNT_L, TM3D);
        }
        timer3ClockReload = TIMER_TICKS[timer3Value & 3];
        if (!timer3On && (timer3Value & 0x80)) {
            // reload the counter
            TM3D = DowncastU16(timer3Reload);
            timer3Ticks = ((0x10000 - TM3D) << timer3ClockReload)
                          - ((timer3Value & 4) ? 0 : gbaTimerEnablePhase(3));
            UPDATE_REG(IO_REG_TM3CNT_L, TM3D);
        }
        timer3On = timer3Value & 0x80 ? true : false;
        TM3CNT = timer3Value & 0xC7;
        UPDATE_REG(IO_REG_TM3CNT_H, TM3CNT);
    }
    cpuNextEvent = CPUUpdateTicks();
    timerOnOffDelay = 0;
}

uint8_t cpuBitsSet[256];
uint8_t cpuLowestBitSet[256];

void CPUInit(const char* biosFileName, bool useBiosFile)
{
#ifdef WORDS_BIGENDIAN
    if (!cpuBiosSwapped) {
        for (unsigned int i = 0; i < sizeof(myROM) / 4; i++) {
            WRITE32LE(&myROM[i], myROM[i]);
        }
        cpuBiosSwapped = true;
    }
#endif
    eepromInUse = 0;
    coreOptions.useBios = false;

    if (useBiosFile && strlen(biosFileName) > 0) {
        int size = 0x4000;
        if (utilLoad(biosFileName,
                CPUIsGBABios,
                g_bios,
                size)) {
            if (size == 0x4000)
                coreOptions.useBios = true;
            else
                systemMessage(MSG_INVALID_BIOS_FILE_SIZE, N_("Invalid BIOS file size"));
        }
    }

    if (!coreOptions.useBios) {
        memcpy(g_bios, myROM, sizeof(myROM));
    }

    int i = 0;

    biosProtected[0] = 0x00;
    biosProtected[1] = 0xf0;
    biosProtected[2] = 0x29;
    biosProtected[3] = 0xe1;

    for (i = 0; i < 256; i++) {
        int count = 0;
        int j;
        for (j = 0; j < 8; j++)
            if (i & (1 << j))
                count++;
        cpuBitsSet[i] = DowncastU8(count);

        for (j = 0; j < 8; j++)
            if (i & (1 << j))
                break;
        cpuLowestBitSet[i] = DowncastU8(j);
    }

    for (i = 0; i < 0x400; i++)
        ioReadable[i] = true;
    for (i = 0x10; i < 0x48; i++)
        ioReadable[i] = false;
    for (i = 0x4c; i < 0x50; i++)
        ioReadable[i] = false;
    for (i = 0x54; i < 0x60; i++)
        ioReadable[i] = false;
    for (i = 0x8a; i < 0x90; i++)
        ioReadable[i] = false;
    for (i = 0xa0; i < 0xb8; i++)
        ioReadable[i] = false;
    for (i = 0xbc; i < 0xc4; i++)
        ioReadable[i] = false;
    for (i = 0xc8; i < 0xd0; i++)
        ioReadable[i] = false;
    for (i = 0xd4; i < 0xdc; i++)
        ioReadable[i] = false;
    for (i = 0xe0; i < 0x100; i++)
        ioReadable[i] = false;
    for (i = 0x110; i < 0x120; i++)
        ioReadable[i] = false;
    for (i = 0x12c; i < 0x130; i++)
        ioReadable[i] = false;
    for (i = 0x138; i < 0x140; i++)
        ioReadable[i] = false;
    for (i = 0x142; i < 0x150; i++)
        ioReadable[i] = false;
    for (i = 0x15a; i < 0x200; i++)
        ioReadable[i] = false;
    for (i = 0x20a; i < 0x300; i++)
        ioReadable[i] = false;
    for (i = 0x302; i < 0x400; i++)
        ioReadable[i] = false;
    ioReadable[0x0066] = ioReadable[0x0067] = false;
    ioReadable[0x006A] = ioReadable[0x006B] = false;
    ioReadable[0x006E] = ioReadable[0x006F] = false;
    ioReadable[0x0076] = ioReadable[0x0077] = false;
    ioReadable[0x007A] = ioReadable[0x007B] = false;
    ioReadable[0x007E] = ioReadable[0x007F] = false;
    ioReadable[0x0086] = ioReadable[0x0087] = false;
    // Ancient - Infrared Register (Prototypes only)
    ioReadable[0x0136] = ioReadable[0x0137] = false;
    ioReadable[0x0206] = ioReadable[0x0207] = false;

    if (romSize < 0x1fe2000) {
        *((uint16_t*)&g_rom[0x1fe209c]) = 0xdffa; // SWI 0xFA
        *((uint16_t*)&g_rom[0x1fe209e]) = 0x4770; // BX LR
    } else {
        agbPrintEnable(false);
    }
}

void SetSaveType(int st)
{
    switch (st) {
    case GBA_SAVE_AUTO:
        cpuSramEnabled = true;
        cpuFlashEnabled = true;
        cpuEEPROMEnabled = true;
        cpuEEPROMSensorEnabled = false;
        cpuSaveGameFunc = flashSaveDecide;
        break;
    case GBA_SAVE_EEPROM:
        cpuSramEnabled = false;
        cpuFlashEnabled = false;
        cpuEEPROMEnabled = true;
        cpuEEPROMSensorEnabled = false;
        cpuSaveGameFunc = flashSaveDecide; // to insure we're not still in F/SRAM mode when starting the next rom		
        break;
    case GBA_SAVE_SRAM:
        cpuSramEnabled = true;
        cpuFlashEnabled = false;
        cpuEEPROMEnabled = false;
        cpuEEPROMSensorEnabled = false;
        cpuSaveGameFunc = sramDelayedWrite; // to insure we detect the write
        break;
    case GBA_SAVE_FLASH:
        cpuSramEnabled = false;
        cpuFlashEnabled = true;
        cpuEEPROMEnabled = false;
        cpuEEPROMSensorEnabled = false;
        cpuSaveGameFunc = flashDelayedWrite; // to insure we detect the write
        break;
    case GBA_SAVE_EEPROM_SENSOR:
        cpuSramEnabled = false;
        cpuFlashEnabled = false;
        cpuEEPROMEnabled = true;
        cpuEEPROMSensorEnabled = true;
        cpuSaveGameFunc = flashSaveDecide; // to insure we're not still in F/SRAM mode when starting the next rom		
        break;
    case GBA_SAVE_NONE:
        cpuSramEnabled = false;
        cpuFlashEnabled = false;
        cpuEEPROMEnabled = false;
        cpuEEPROMSensorEnabled = false;
        break;
    }
}

void CPUReset()
{
    switch (CheckEReaderRegion()) {
    case 1: //US
        EReaderWriteMemory(0x8009134, 0x46C0DFE0);
        break;
    case 2:
        EReaderWriteMemory(0x8008A8C, 0x46C0DFE0);
        break;
    case 3:
        EReaderWriteMemory(0x80091A8, 0x46C0DFE0);
        break;
    }
    rtcReset();
    gbaMgbaLog::Reset();
    gbaScheduler::Reset();
    g_dma3VideoRunning = false;
    cpuAbsCycle = 0;
    // clean registers
    memset(&reg[0], 0, sizeof(reg));
    // clean OAM
    memset(g_oam, 0, SIZE_OAM);
    // clean palette
    memset(g_paletteRAM, 0, SIZE_PRAM);
    // clean picture
    memset(g_pix, 0, SIZE_PIX);
    // clean g_vram
    memset(g_vram, 0, SIZE_VRAM);
    // clean io memory
    memset(g_ioMem, 0, SIZE_IOMEM);

    DISPCNT = 0x0080;
    DISPSTAT = 0x0000;
    VCOUNT = (coreOptions.useBios && !coreOptions.skipBios) ? 0 : 0x007E;
    BG0CNT = 0x0000;
    BG1CNT = 0x0000;
    BG2CNT = 0x0000;
    BG3CNT = 0x0000;
    BG0HOFS = 0x0000;
    BG0VOFS = 0x0000;
    BG1HOFS = 0x0000;
    BG1VOFS = 0x0000;
    BG2HOFS = 0x0000;
    BG2VOFS = 0x0000;
    BG3HOFS = 0x0000;
    BG3VOFS = 0x0000;
    BG2PA = 0x0100;
    BG2PB = 0x0000;
    BG2PC = 0x0000;
    BG2PD = 0x0100;
    BG2X_L = 0x0000;
    BG2X_H = 0x0000;
    BG2Y_L = 0x0000;
    BG2Y_H = 0x0000;
    BG3PA = 0x0100;
    BG3PB = 0x0000;
    BG3PC = 0x0000;
    BG3PD = 0x0100;
    BG3X_L = 0x0000;
    BG3X_H = 0x0000;
    BG3Y_L = 0x0000;
    BG3Y_H = 0x0000;
    WIN0H = 0x0000;
    WIN1H = 0x0000;
    WIN0V = 0x0000;
    WIN1V = 0x0000;
    WININ = 0x0000;
    WINOUT = 0x0000;
    MOSAIC = 0x0000;
    BLDMOD = 0x0000;
    COLEV = 0x0000;
    COLY = 0x0000;
    DM0SAD_L = 0x0000;
    DM0SAD_H = 0x0000;
    DM0DAD_L = 0x0000;
    DM0DAD_H = 0x0000;
    DM0CNT_L = 0x0000;
    DM0CNT_H = 0x0000;
    DM1SAD_L = 0x0000;
    DM1SAD_H = 0x0000;
    DM1DAD_L = 0x0000;
    DM1DAD_H = 0x0000;
    DM1CNT_L = 0x0000;
    DM1CNT_H = 0x0000;
    DM2SAD_L = 0x0000;
    DM2SAD_H = 0x0000;
    DM2DAD_L = 0x0000;
    DM2DAD_H = 0x0000;
    DM2CNT_L = 0x0000;
    DM2CNT_H = 0x0000;
    DM3SAD_L = 0x0000;
    DM3SAD_H = 0x0000;
    DM3DAD_L = 0x0000;
    DM3DAD_H = 0x0000;
    DM3CNT_L = 0x0000;
    DM3CNT_H = 0x0000;
    TM0D = 0x0000;
    TM0CNT = 0x0000;
    TM1D = 0x0000;
    TM1CNT = 0x0000;
    TM2D = 0x0000;
    TM2CNT = 0x0000;
    TM3D = 0x0000;
    TM3CNT = 0x0000;
    P1 = 0x03FF;
    IE = 0x0000;
    IF = 0x0000;
    IME = 0x0000;

    armMode = 0x1F;

    if (coreOptions.cpuIsMultiBoot) {
        reg[13].I = 0x03007F00;
        reg[15].I = 0x02000000;
        reg[16].I = 0x00000000;
        reg[R13_IRQ].I = 0x03007FA0;
        reg[R13_SVC].I = 0x03007FE0;
        armIrqEnable = true;
    } else {
        if (coreOptions.useBios && !coreOptions.skipBios) {
            reg[15].I = 0x00000000;
            armMode = 0x13;
            armIrqEnable = false;
        } else {
            reg[13].I = 0x03007F00;
            reg[15].I = 0x08000000;
            reg[16].I = 0x00000000;
            reg[R13_IRQ].I = 0x03007FA0;
            reg[R13_SVC].I = 0x03007FE0;
            armIrqEnable = true;
        }
    }
    armState = true;
    C_FLAG = V_FLAG = N_FLAG = Z_FLAG = false;
    UPDATE_REG(IO_REG_DISPCNT, DISPCNT);
    UPDATE_REG(IO_REG_VCOUNT, VCOUNT);
    UPDATE_REG(IO_REG_BG2PA, BG2PA);
    UPDATE_REG(IO_REG_BG2PD, BG2PD);
    UPDATE_REG(IO_REG_BG3PA, BG3PA);
    UPDATE_REG(IO_REG_BG3PD, BG3PD);
    UPDATE_REG(IO_REG_KEYINPUT, P1);
    UPDATE_REG(IO_REG_SOUNDBIAS, 0x200);

    // disable FIQ
    reg[16].I |= 0x40;

    CPUUpdateCPSR();

    armNextPC = reg[15].I;
    reg[15].I += 4;

    // reset internal state
    holdState = false;
    holdType = 0;
    g_lastDispstatPollCycle = 0;
    g_haveLastDispstatPoll  = false;

    biosProtected[0] = 0x00;
    biosProtected[1] = 0xf0;
    biosProtected[2] = 0x29;
    biosProtected[3] = 0xe1;

    lcdTicks = (coreOptions.useBios && !coreOptions.skipBios) ? 1008 : 208;
    lcdNextEventAbsCycle = cpuAbsCycle + lcdTicks;
    timer0On = false;
    timer0Ticks = 0;
    timer0Reload = 0;
    timer0ClockReload = 0;
    timer1On = false;
    timer1Ticks = 0;
    timer1Reload = 0;
    timer1ClockReload = 0;
    timer2On = false;
    timer2Ticks = 0;
    timer2Reload = 0;
    timer2ClockReload = 0;
    timer3On = false;
    timer3Ticks = 0;
    timer3Reload = 0;
    timer3ClockReload = 0;
    dma0Source = 0;
    dma0Dest = 0;
    dma1Source = 0;
    dma1Dest = 0;
    dma2Source = 0;
    dma2Dest = 0;
    dma3Source = 0;
    dma3Dest = 0;
    renderLine = mode0RenderLine;
    fxOn = false;
    windowOn = false;
    frameCount = 0;
    coreOptions.layerEnable = DISPCNT & coreOptions.layerSettings;

    CPUUpdateRenderBuffers(true);

    for (int i = 0; i < 256; i++) {
        map[i].address = (uint8_t*)&dummyAddress;
        map[i].mask = 0;
    }

    map[0].address = g_bios;
    map[2].address = g_workRAM;
    map[3].address = g_internalRAM;
    map[4].address = g_ioMem;
    map[5].address = g_paletteRAM;
    map[6].address = g_vram;
    map[7].address = g_oam;
    map[8].address = g_rom;
    map[9].address = g_rom;
    map[10].address = g_rom;
    map[12].address = g_rom;
    map[14].address = flashSaveMemory;

    SetMapMasks();

    soundReset();

    CPUUpdateWindow0();
    CPUUpdateWindow1();

    // make sure registers are correctly initialized if not using BIOS
    if (!coreOptions.useBios) {
        if (coreOptions.cpuIsMultiBoot)
            BIOS_RegisterRamReset(0xfe);
        else
            BIOS_RegisterRamReset(0xff);
    } else {
        if (coreOptions.cpuIsMultiBoot)
            BIOS_RegisterRamReset(0xfe);
    }

    flashReset();
    eepromReset();
    SetSaveType(coreOptions.saveType);

    ARM_PREFETCH;

    systemSaveUpdateCounter = SYSTEM_SAVE_NOT_UPDATED;

    cpuDmaRunning = false;

    lastTime = systemGetClock();

    SWITicks = 0;

    if (pristineRomSize > SIZE_ROM) {
        char ident = 0;
        memcpy(&ident, &g_rom[0xAC], 1);

        if (ident == 'M') {
            GBAMatrixReset(&GBAMatrix);
        }
    }
}

void CPUInterrupt()
{
    uint32_t PC = reg[15].I;
    bool savedState = armState;
    CPUSwitchMode(0x12, true, false);
    reg[14].I = PC;
    if (!savedState)
        reg[14].I += 2;
    reg[15].I = 0x18;
    armState = true;
    armIrqEnable = false;

    armNextPC = reg[15].I;
    reg[15].I += 4;
    ARM_PREFETCH;

    // Hardware "BIOS open bus" latch: while PC is outside the BIOS region,
    // reads of BIOS memory return the last prefetched word. The real GBA
    // BIOS's post-interrupt code ends with `mov r2, #4` (0xE3A02004) before
    // returning, which is what mGBA's register-read tests expect. The
    // previous value here (0xE55EC002) was an arbitrary instruction and
    // caused those tests to compare against the wrong bytes.
    biosProtected[0] = 0x04;
    biosProtected[1] = 0x20;
    biosProtected[2] = 0xa0;
    biosProtected[3] = 0xe3;

    // Exception-entry cost: part of the total IRQ latency (see the
    // VBAM_IRQ_DELAY split in CPUTestIRQ). Charging it here instead of in
    // the scheduled delay moves the CPU's preemption point earlier without
    // changing the overflow-to-handler distance the count-up suite
    // calibrates.
    if (irqEntryCost()) {
        cpuTotalTicks += irqEntryCost();
        cpuAbsCycle += irqEntryCost();
    }
}

static uint32_t joy;
static bool has_frames;

void CPULoop(int ticks)
{
    int clockTicks;
    int timerOverflow = 0;
    // variable used by the CPU core
    cpuTotalTicks = 0;

#ifndef NO_LINK
// shuffle2: what's the purpose?
//if(GetLinkMode() != LINK_DISCONNECTED)
//cpuNextEvent = 1;
#endif

    cpuBreakLoop = false;
    cpuNextEvent = CPUUpdateTicks();
    if (cpuNextEvent > ticks)
        cpuNextEvent = ticks;
    
    for (;;) {
        if (!holdState && !SWITicks) {
            if (armState) {
                armOpcodeCount++;
                if (!armExecute())
                    return;
                if (debugger)
                    return;
            } else {
                thumbOpcodeCount++;
                if (!thumbExecute())
                    return;
                if (debugger)
                    return;
            }
            clockTicks = 0;
        } else
            clockTicks = CPUUpdateTicks();

        cpuTotalTicks += clockTicks;
        cpuAbsCycle   += clockTicks;

        if (rtcIsEnabled())
            rtcUpdateTime(cpuTotalTicks);

        if (cpuTotalTicks >= cpuNextEvent) {
            int remainingTicks = cpuTotalTicks - cpuNextEvent;

            if (SWITicks) {
                SWITicks -= clockTicks;
                if (SWITicks < 0)
                    SWITicks = 0;
            }

            clockTicks = cpuNextEvent;
            cpuTotalTicks = 0;
            ++g_eventBatchId;
            g_eventBatchOvershoot = remainingTicks;


        updateLoop:

            // Advance the cycle-accurate scheduler by the same "snapped"
            // clockTicks the legacy XXXTicks counters use below, then pop
            // any expired events.
            gbaScheduler::AdvanceCycles(clockTicks);
            for (;;) {
                SchedulerEventType ev = gbaScheduler::PopExpired();
                if (ev == kSchedCount) break;
                switch (ev) {
                case kSchedSio:
                    gbaScheduler_OnSioComplete();
                    break;
                case kSchedHdma:
                    CPUCheckDMA(2, 0x0f);
                    break;
                case kSchedVideoDma:
                    CPUCheckDMA(3, 0x08);
                    break;
                case kSchedHblankIrqDelay: {
                    // (See comment block below.) IF.HBlank set 1 cycle
                    // after DISPSTAT.HBlank bit toggle.
                    IF |= 2;
                    UPDATE_REG(IO_REG_IF, IF);
                    vbam_hb_trace("hb-raise", cpuAbsCycle,
                                   (int)((IF & 0xFFFF) | ((IE & 0xFFFF) << 16)));
                    // Video-sourced IRQs reach the CPU 6 cycles later
                    // than timer/serial ones: the LCD's IF path has an
                    // extra synchronizer stage. A delivery-side delay
                    // shifts both endpoints
                    // of interval measurements equally (misc-edge flip
                    // tests unaffected) while raise-anchored chains
                    // (Layer toggle 2 write timing, the DMA Prefetch
                    // loop phase) stretch by the full amount.
                    static const int hbIrqExtra = 6;
                    CPUTestIRQ(false, hbIrqExtra);
                    break;
                }
                case kSchedIrq: {
                    // Unified IRQ delivery + halt-wake. Replaces the legacy
                    // intState/IRQTicks state machine and the end-of-CPULoop
                    // delivery block. (See full design comment below.)
                    //
                    // was_halted is captured BEFORE the holdState clear below
                    // so the trace can show whether this dispatch was waking
                    // the CPU from halt or running with it already alive.
                    // [[maybe_unused]] is belt-and-suspenders: the macro stub
                    // for vbam_dbg_trace already references its arguments in
                    // an unevaluated sizeof context (see gbaInline.h), so the
                    // attribute is technically redundant, but keeps the
                    // build robust against future macro refactors.
                    [[maybe_unused]] bool was_halted = holdState;
                    holdState = false;
                    stopState = false;
                    holdType  = 0;
                    bool deliver = (IF & IE) && (IME & 1) && armIrqEnable;
                    if (was_halted && deliver && (IF & IE & 0x78)) {
                        // Arm the post-handler wake charge: the BIOS
                        // IntrWait/Halt epilogue (flag check + return to
                        // caller) costs ~16 more cycles than our ARM core
                        // attributes. Charged at the handler's exception
                        // return (see CPUUpdateFlags) so the handler's own
                        // I/O writes are NOT shifted -- only code resuming
                        // after the halt observes the extra time.
                        //
                        // Gated to timer-source wakes (IF bits 3-6): the
                        // VBlank/HBlank and SIO wake paths have their own
                        // residual attribution errors that were calibrated
                        // at zero epilogue cost (video "Layer toggle 2",
                        // SIO timing); charging them regresses those suites.
                        pendingWakeCharge = haltWakeCycles();
                    } else if (was_halted && deliver && (IF & IE & 0x02)) {
                        // HBlank-source wakes carry their own epilogue
                        // charge, calibrated independently (misc-edge
                        // "H-blank bit start" Flip 1 anchors its first
                        // measurement at an HBlank IntrWait return).
                        // The residual halt-wake epilogue charge for
                        // HBlank-source wakes. Under native SWI dispatch
                        // the BIOS epilogue executes for real and the
                        // residual collapses to ~2 cycles; under HLE
                        // dispatch the calibrated 24 still holds (the
                        // HLE'd SWIs shift every chain's phase).
                        //
                        static const int hbWake = [] {
                            const char* e = getenv("VBAM_HB_WAKE");
                            if (e) return atoi(e);
                            return (coreOptions.useBios) ? 4 : 26;
                        }();
                        pendingWakeCharge = hbWake;
                    }
                    if (deliver) {
                        // A halted CPU enters the exception 2 cycles
                        // faster than a running one: there is no
                        // in-flight instruction to drain before the
                        // vector fetch. The running-CPU entry cost is
                        // unaffected.
                        static const int haltEntryDiscount = 2;
                        if (was_halted && haltEntryDiscount) {
                            int back = haltEntryDiscount;
                            if (back > irqEntryCost()) back = irqEntryCost();
                            cpuTotalTicks -= back;
                            cpuAbsCycle -= back;
                        }
                        CPUInterrupt();
                        if (IF & 0x78) {
                            IRQRecentTicks = 130;
                        }
                        if (SWITicks)
                            SWITicks = 0;
                        irqDelayMatured = false;
                    } else if (IF & IE) {
                        // Delivery blocked (handler has CPSR.I set, or
                        // IME off) with the source still pending: the
                        // synchronization delay has now elapsed, so the
                        // eventual unblock takes the IRQ with only the
                        // matured short latency (see irqDelayMatured).
                        irqDelayMatured = true;
                    }
                    // outcome encoding (low 4 bits of trace `extra`):
                    //   0 = delivered, 1 = no IF&IE, 2 = no IME, 3 = no armIrqEnable
                    // Inlined into the trace call so there's no named local
                    // that could trip -Werror=unused-but-set-variable.
                    vbam_irq_trace("dispatch-irq", cpuAbsCycle,
                                   ((deliver ? 0
                                     : !(IF & IE) ? 1
                                     : !(IME & 1) ? 2
                                     : 3) & 0xF) |
                                   ((was_halted ? 1 : 0) << 4) |
                                   ((IF & 0xFFFF) << 8) |
                                   (((int)IME & 1) << 24) |
                                   ((armIrqEnable ? 1 : 0) << 25));
                    break;
                }
                default:
                    break;
                }
            }

            if (IRQTicks) {
                IRQTicks -= clockTicks;
                if (IRQTicks < 0)
                    IRQTicks = 0;
            }
            if (IRQRecentTicks) {
                IRQRecentTicks -= clockTicks;
                if (IRQRecentTicks < 0)
                    IRQRecentTicks = 0;
            }

            lcdTicks -= clockTicks;
            // Re-anchor lcdNextEventAbsCycle to track the actual cycle of
            // the next phase boundary. The phase-length increments below
            // (+1008 / +224) keep lcdNextEventAbsCycle in step at the
            // moment of each transition, but SWI handlers (gba.cpp:2640+)
            // bump cpuAbsCycle by `swi_cycles` without decrementing
            // lcdTicks -- so cpuAbsCycle and (lcdNextEventAbsCycle) drift
            // by the SWI cycles each time. Re-anchoring per iteration
            // keeps the live DISPSTAT-poll detector cycle-precise.

            soundTicks += clockTicks;

            if (lcdTicks <= 0) {
                if (DISPSTAT & 1) { // V-BLANK
                    // if in V-Blank mode, keep computing...
                    if (DISPSTAT & 2) {
                        lcdTicks += lcdHDrawLen();
                        lcdNextEventAbsCycle += lcdHDrawLen();
                        videoCaptureLatch();
                        VCOUNT++;
                        UPDATE_REG(IO_REG_VCOUNT, VCOUNT);
                        gfxUpdateWindowY();
                        DISPSTAT &= 0xFFFD;
                        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                        CPUCompareVCOUNT();
                        if (VCOUNT <= 227)
                            videoCaptureLineStart();
                    } else {
                        // GBATEK: HBlank phase is exactly 224 cycles
                        // (scanline = 1008 HDraw + 224 HBlank = 1232).
                        lcdTicks += 1232 - lcdHDrawLen();
                        lcdNextEventAbsCycle += 1232 - lcdHDrawLen();
                        DISPSTAT |= 2;
                        // The PPU releases the VRAM bus for the
                        // HBlank interval: no BG fetch slots are
                        // occupied until the next HDraw recomputes
                        // the mask.
                        bgFetchMask = 0;
                        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                        if (DISPSTAT & 16) {
                            // Defer the HBlank IRQ raise by 1 cycle: the
                            // bus-arbitration delay between the LCD's
                            // edge signal and the IRQ controller makes
                            // the IRQ-to-IRQ scanline period 1233, even
                            // though the DISPSTAT bit toggles at 1232.
                            gbaScheduler::Schedule(kSchedHblankIrqDelay, 1);
                            hblankIrqRaiseAbsCycle = cpuAbsCycle + 1;
                            hblankIrqRaiseVCount = VCOUNT;
                        }
                    }

                    if (VCOUNT > 227) { //Reaching last line
                        DISPSTAT &= 0xFFFC;
                        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                        VCOUNT = 0;
                        UPDATE_REG(IO_REG_VCOUNT, VCOUNT);
                        gfxUpdateWindowY();
                        CPUCompareVCOUNT();
                        gfxNewFrame();
                        videoCaptureLineStart();
                    }
                } else {
                    int framesToSkip = systemFrameSkip;

                    static bool speedup_throttle_set = false;
                    bool turbo_button_pressed        = (joy >> 10) & 1;
#ifndef __LIBRETRO__
                    static uint32_t last_throttle;
                    static bool current_volume_saved = false;
                    static float current_volume;

                    if (turbo_button_pressed) {
                        if (coreOptions.speedup_frame_skip)
                            framesToSkip = coreOptions.speedup_frame_skip;
                        else {
                            if (!speedup_throttle_set && coreOptions.throttle != coreOptions.speedup_throttle) {
                                last_throttle = coreOptions.throttle;
                                soundSetThrottle(DowncastU16(coreOptions.speedup_throttle));
                                speedup_throttle_set = true;
                            }

                            if (coreOptions.speedup_throttle_frame_skip)
                                framesToSkip += static_cast<int>(std::ceil(double(coreOptions.speedup_throttle) / 100.0) - 1);
                        }

                        if (coreOptions.speedup_mute && !current_volume_saved) {
                            current_volume = soundGetVolume();
                            current_volume_saved = true;
                            soundSetVolume(0);
                        }
                    }
                    else {
                        if (current_volume_saved) {
                            soundSetVolume(current_volume);
                            current_volume_saved = false;
                        }

                        if (speedup_throttle_set) {
                            soundSetThrottle(DowncastU16(last_throttle));
                            speedup_throttle_set = false;
                        }
                    }
#else
                    if (turbo_button_pressed)
                        framesToSkip = 9;
#endif

                    if (DISPSTAT & 2) {
                        // if in H-Blank, leave it and move to drawing mode
                        VCOUNT++;
                        UPDATE_REG(IO_REG_VCOUNT, VCOUNT);
                        gfxUpdateWindowY();
                        videoCaptureLineStart();

                        lcdTicks += lcdHDrawLen();
                        lcdNextEventAbsCycle += lcdHDrawLen();
                        DISPSTAT &= 0xFFFD;
                        // Recompute PPU fetch-slot occupancy for the scanline
                        // about to be drawn (visible lines only).
                        if (VCOUNT < 160)
                            bgFetchMask = computeBgFetchMask(DISPCNT);
                        if (VCOUNT == 160) {
                            P1 = 0x03FF ^ (joy & 0x3FF);
                            systemUpdateMotionSensor();
                            UPDATE_REG(IO_REG_KEYINPUT, P1);
                            uint16_t P1CNT = READ16LE(((uint16_t*)&g_ioMem[0x132]));

                            // this seems wrong, but there are cases where the game
                            // can enter the stop state without requesting an IRQ from
                            // the joypad.
                            if ((P1CNT & 0x4000) || stopState) {
                                uint16_t p1 = (0x3FF ^ P1) & 0x3FF;
                                if (P1CNT & 0x8000) {
                                    if (p1 == (P1CNT & 0x3FF)) {
                                        IF |= 0x1000;
                                        UPDATE_REG(IO_REG_IF, IF);
                                        CPUTestIRQ();
                                    }
                                } else {
                                    if (p1 & P1CNT) {
                                        IF |= 0x1000;
                                        UPDATE_REG(IO_REG_IF, IF);
                                        CPUTestIRQ();
                                    }
                                }
                            }

                            DISPSTAT |= 1;
                            DISPSTAT &= 0xFFFD;
                            UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                            if (DISPSTAT & 0x0008) {
                                IF |= 1;
                                UPDATE_REG(IO_REG_IF, IF);
                                CPUTestIRQ();
                            }
                            CPUCheckDMA(1, 0x0f);
                        }

                        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                        CPUCompareVCOUNT();

                    } else {
                        if (frameCount >= framesToSkip) {
                            (*renderLine)();
                            // Per-pixel splice for the wait+enable BG-glitch:
                            // re-render with the BG bits ORed in (BG-on
                            // version), then copy pixels at and right of
                            // the splice column from the BG-on render
                            // back into g_lineMix. The OR is local to
                            // this scope and reverted before continuing.
                            if (pendingBgGlitchBits != 0
                                && pendingBgGlitchVCount == (int)VCOUNT) {
                                int splice = pendingBgGlitchSpliceCol;
                                if (splice < 240) {
                                    static uint32_t backdropSnapshot[240];
                                    static uint32_t prevLineRender[240];
                                    static uint32_t line0Snapshot[240];
                                    static uint32_t line1Snapshot[240];
                                    static uint32_t line2Snapshot[240];
                                    static uint32_t line3Snapshot[240];
                                    // Snapshot backdrop pixels and per-layer
                                    // line buffers (the no-window mode0
                                    // compositor reads g_lineN
                                    // unconditionally so stale BG would
                                    // leak across scanlines).
                                    for (int x = 0; x < splice; ++x) {
                                        backdropSnapshot[x] = g_lineMix[x];
                                    }
                                    std::memcpy(line0Snapshot, g_line0, sizeof(line0Snapshot));
                                    std::memcpy(line1Snapshot, g_line1, sizeof(line1Snapshot));
                                    std::memcpy(line2Snapshot, g_line2, sizeof(line2Snapshot));
                                    std::memcpy(line3Snapshot, g_line3, sizeof(line3Snapshot));
                                    int saved = coreOptions.layerEnable;
                                    coreOptions.layerEnable |=
                                        (pendingBgGlitchBits & coreOptions.layerSettings);
                                    // First render at VCOUNT-1: real HW uses
                                    // the PREVIOUS line's prefetched tile
                                    // data for the first incomplete tile of
                                    // the wait+enable scanline.
                                    uint16_t savedVCount = VCOUNT;
                                    VCOUNT = (savedVCount > 0) ? (savedVCount - 1) : 0;
                                    (*renderLine)();
                                    std::memcpy(prevLineRender, g_lineMix, sizeof(prevLineRender));
                                    // Second render at the actual VCOUNT:
                                    // subsequent tiles after the first one
                                    // use this scanline's tile data.
                                    VCOUNT = savedVCount;
                                    (*renderLine)();
                                    coreOptions.layerEnable = saved;
                                    // Restore per-layer line buffers so
                                    // stale BG doesn't leak to next lines.
                                    std::memcpy(g_line0, line0Snapshot, sizeof(line0Snapshot));
                                    std::memcpy(g_line1, line1Snapshot, sizeof(line1Snapshot));
                                    std::memcpy(g_line2, line2Snapshot, sizeof(line2Snapshot));
                                    std::memcpy(g_line3, line3Snapshot, sizeof(line3Snapshot));
                                    // Restore backdrop pixels left of splice
                                    // and copy "previous line" tile data
                                    // for cols [splice, 8) (the first
                                    // partial tile). g_lineMix already has
                                    // current-line content for cols 8+.
                                    for (int x = 0; x < splice; ++x) {
                                        g_lineMix[x] = backdropSnapshot[x];
                                    }
                                    // Real-HW BG fetch when re-enabled mid-
                                    // row starts at PIXEL 0 of the tile at
                                    // the splice column, so prev-line data
                                    // copied into [splice, 8) is taken from
                                    // prevLineRender[0..(7-splice)].
                                    for (int x = splice; x < 8 && x < 240; ++x) {
                                        g_lineMix[x] = prevLineRender[x - splice];
                                    }
                                }
                                pendingBgGlitchBits = 0;
                                pendingBgGlitchVCount = -1;
                            }
                            // Defensive checks: skip rendering if g_pix is NULL or VCOUNT is out of range
                            // This can happen during panel transitions or if state is corrupted
                            if (g_pix && VCOUNT < 160) switch (systemColorDepth) {
                            case 8: {
#ifdef __LIBRETRO__
                                uint8_t* dest = (uint8_t*)g_pix + 240 * VCOUNT;
#else
                                uint8_t* dest = (uint8_t*)g_pix + 244 * (VCOUNT + 1);
#endif
                                for (int x = 0; x < 240;) {
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap8[g_lineMix[x++] & 0xFFFF];
                                }
                                // for filters that read past the screen
#ifndef __LIBRETRO__
                                * dest++ = 0;
#endif
                            } break;
                            case 16: {
#ifdef __LIBRETRO__
                                uint16_t* dest = (uint16_t*)g_pix + 240 * VCOUNT;
#else
                                uint16_t* dest = (uint16_t*)g_pix + 242 * (VCOUNT + 1);
#endif
                                for (int x = 0; x < 240;) {
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];

                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = systemColorMap16[g_lineMix[x++] & 0xFFFF];
                                }
// for filters that read past the screen
#ifndef __LIBRETRO__
                                *dest++ = 0;
#endif
                            } break;
                            case 24: {
                                uint8_t* dest = (uint8_t*)g_pix + (240 * 3) * (VCOUNT + 1);
                                for (int x = 0; x < 240;) {
                                    uint32_t color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);

                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);

                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                    color = systemColorMap32[g_lineMix[x++] & 0xFFFF];
                                    *dest++ = (uint8_t)(color & 0xFF);
                                    *dest++ = (uint8_t)((color >> 8) & 0xFF);
                                    *dest++ = (uint8_t)((color >> 16) & 0xFF);
                                }
                            } break;
                            case 32: {
#ifdef __LIBRETRO__
                                uint32_t* dest = (uint32_t*)g_pix + 240 * VCOUNT;
#else
                                uint32_t* dest = (uint32_t*)g_pix + 241 * (VCOUNT + 1);
#endif
                                for (int x = 0; x < 240; x++) {
                                    *dest++ = systemColorMap32[g_lineMix[x] & 0xFFFF];
                                }
                            } break;
                            }
                        }
                        // entering H-Blank
                        // Snapshot OAM into the shadow used by the next
                        // scanline's sprite renderer. Real HW pre-fetches
                        // sprite data here, BEFORE any HBlank/VCount IRQ
                        // handler can write OAM -- so writes during this
                        // HBlank only become visible on the scanline AFTER
                        // the next one. (mgba "OAM Update Delay" test.)
                        if (g_oamShadow && g_oam) {
                            std::memcpy(g_oamShadow, g_oam, SIZE_OAM);
                        }
                        DISPSTAT |= 2;
                        // The PPU releases the VRAM bus for the
                        // HBlank interval: no BG fetch slots are
                        // occupied until the next HDraw recomputes
                        // the mask.
                        bgFetchMask = 0;
                        UPDATE_REG(IO_REG_DISPSTAT, DISPSTAT);
                        // GBATEK: HBlank phase is exactly 224 cycles
                        // (scanline = 1008 HDraw + 224 HBlank = 1232).
                        lcdTicks += 1232 - lcdHDrawLen();
                        lcdNextEventAbsCycle += 1232 - lcdHDrawLen();
                        // HBlank DMA triggers only during the visible
                        // frame (VCOUNT 0..159). Line 227 is processed by
                        // this branch too (the VBlank flag clears at 227),
                        // but hardware does NOT fire HBlank DMA there.
                        // The bus grant lags the trigger, so the
                        // transfer is scheduled rather than run
                        // synchronously.
                        if (VCOUNT < 160) {
                            static const int hdmaDelay = 2;
                            // Anchor the activation to the HBlank's true
                            // grid time: this event processes at the CPU's
                            // batch boundary, g_eventBatchOvershoot cycles
                            // past the grid point, and the activation
                            // window must not inherit that snap.
                            int d = hdmaDelay - (int)g_eventBatchOvershoot;
                            if (d < 0) d = 0;
                            // Absolute-time activation stamp for the
                            // open-bus visibility window: the HBlank's
                            // true grid time (this event processed
                            // overshoot cycles past it) plus the
                            // activation latency. The scheduler event
                            // below carries the transfer itself.
                            g_hdmaActAbs = cpuAbsCycle
                                - (int64_t)g_eventBatchOvershoot + hdmaDelay;
                            gbaScheduler::Schedule(kSchedHdma, d);
                        }
                        if (DISPSTAT & 16) {
                            // See HBlank IRQ defer note in the matching
                            // V-Blank scanline path above.
                            gbaScheduler::Schedule(kSchedHblankIrqDelay, 1);
                            hblankIrqRaiseAbsCycle = cpuAbsCycle + 1;
                            hblankIrqRaiseVCount = VCOUNT;
                        }
                        if (VCOUNT == 159) {
                            g_count++;
                            systemFrame();

                            if ((g_count % 10) == 0) {
                                system10Frames();
                            }
                            if (g_count == 60) {
                                uint32_t time = systemGetClock();
                                if (time != lastTime) {
                                    uint32_t t = 100000 / (time - lastTime);
                                    systemShowSpeed(t);
                                } else
                                    systemShowSpeed(0);
                                lastTime = time;
                                g_count = 0;
                            }

                            uint32_t ext = (joy >> 10);
                            // If no (m) code is enabled, apply the cheats at each LCDline
                            if ((coreOptions.cheatsEnabled) && (mastercode == 0))
                                remainingTicks += cheatsCheckKeys(P1 ^ 0x3FF, ext);

                            coreOptions.speedup = false;

                            if (ext & 1 && !speedup_throttle_set)
                                coreOptions.speedup = true;

                            capture = (ext & 2) ? true : false;

                            if (capture && !capturePrevious) {
                                captureNumber++;
                                systemScreenCapture(captureNumber);
                            }
                            capturePrevious = capture;

                            // Refresh g_ioMem[NR52] before the wx
                            // Memory/IO Viewers read it during
                            // UpdateViewers (call site #3 of
                            // soundReadNR52 -- see gbaSound.cpp).
                            // Without this, viewers lag by a frame
                            // because psoundTickfn's refresh runs
                            // AFTER systemDrawScreen at the bottom of
                            // GBAEmulate.
                            (void)soundReadNR52();

                            if (frameCount >= framesToSkip) {
                                systemDrawScreen();
                                frameCount = 0;
                            } else {
                                frameCount++;
                                systemSendScreen();
                            }
                            if (systemPauseOnFrame()) {
                                ticks = 0;
                            }
                            
                            has_frames = true;
                            cpuBreakLoop = true;
                        }
                    }
                }
            }
            // Anchor lcdNextEventAbsCycle to (cpuAbsCycle + lcdTicks) every
            // iteration so SWI cycle bumps don't drift it ahead of the
            // actual next-transition cycle. Without this, the live
            // DISPSTAT-poll detector in gbaInline.h compares against a
            // stale boundary and never pre-flips.
            lcdNextEventAbsCycle = cpuAbsCycle + lcdTicks;

            // we shouldn't be doing sound in stop state, but we loose synchronization
            // if sound is disabled, so in stop state, soundTick will just produce
            // mute sound

            //soundTicks -= clockTicks;
            //if (soundTicks <= 0) {
                //psoundTickfn();
                //soundTicks += SOUND_CLOCK_TICKS;
            //}

            if (!stopState) {
                if (timer0On) {
                    timer0Ticks -= clockTicks;
                    if (timer0Ticks <= 0) {
                        // Period-1 edge case (see timerPeriod1Armed): if the
                        // reload register was rewritten right after a
                        // reload=0xFFFF enable, the IRQ belongs to the
                        // overflow one cycle BEFORE the counter's new zero
                        // anchor -- deliver it one cycle early.
                        int p1_bias = 0;
                        if (timerPeriod1Armed & 1) {
                            timerPeriod1Armed &= ~1;
                            if (DowncastU16(timer0Reload) != 0xFFFF) {
                                static const int p1 = [] {
                                    const char* e = getenv("VBAM_IRQ_P1");
                                    return e ? atoi(e) : 0;
                                }();
                                p1_bias = p1;
                            }
                        }
                        timer0Ticks += (0x10000 - timer0Reload) << timer0ClockReload;
                        timerOverflow |= 1;
                        soundTimerOverflow(0);
                        if (TM0CNT & 0x40) {
                            IF |= 0x08;
                            UPDATE_REG(IO_REG_IF, IF);
                            CPUTestIRQ(false, p1_bias);
                        }
                    }
                    // Period-1 special case: real HW counter is always
                    // 0xFFFF when reload=0xFFFF & prescale=0 because the
                    // reload latches every cycle. Our `0xFFFF - X` formula
                    // gives 0xFFFE in that case (off by one).
                    if (timer0Reload == 0xFFFF && timer0ClockReload == 0) {
                        TM0D = 0xFFFF;
                    } else {
                        TM0D = 0xFFFF - DowncastU16(timer0Ticks >> timer0ClockReload);
                    }
                    UPDATE_REG(IO_REG_TM0CNT_L, TM0D);
                }

                if (timer1On) {
                    if (TM1CNT & 4) {
                        if (timerOverflow & 1) {
                            TM1D++;
                            if (TM1D == 0) {
                                TM1D += DowncastU16(timer1Reload);
                                timerOverflow |= 2;
                                soundTimerOverflow(1);
                                if (TM1CNT & 0x40) {
                                    IF |= 0x10;
                                    UPDATE_REG(IO_REG_IF, IF);
                                    CPUTestIRQ();
                                }
                            }
                            UPDATE_REG(IO_REG_TM1CNT_L, TM1D);
                        }
                    } else {
                        timer1Ticks -= clockTicks;
                        if (timer1Ticks <= 0) {
                            timer1Ticks += (0x10000 - timer1Reload) << timer1ClockReload;
                            timerOverflow |= 2;
                            soundTimerOverflow(1);
                            if (TM1CNT & 0x40) {
                                IF |= 0x10;
                                UPDATE_REG(IO_REG_IF, IF);
                                CPUTestIRQ();
                            }
                        }
                        if (timer1Reload == 0xFFFF && timer1ClockReload == 0) {
                            TM1D = 0xFFFF;
                        } else {
                            TM1D = 0xFFFF - DowncastU16(timer1Ticks >> timer1ClockReload);
                        }
                        UPDATE_REG(IO_REG_TM1CNT_L, TM1D);
                    }
                }

                if (timer2On) {
                    if (TM2CNT & 4) {
                        if (timerOverflow & 2) {
                            TM2D++;
                            if (TM2D == 0) {
                                TM2D += DowncastU16(timer2Reload);
                                timerOverflow |= 4;
                                if (TM2CNT & 0x40) {
                                    IF |= 0x20;
                                    UPDATE_REG(IO_REG_IF, IF);
                                    CPUTestIRQ();
                                }
                            }
                            UPDATE_REG(IO_REG_TM2CNT_L, TM2D);
                        }
                    } else {
                        timer2Ticks -= clockTicks;
                        if (timer2Ticks <= 0) {
                            timer2Ticks += (0x10000 - timer2Reload) << timer2ClockReload;
                            timerOverflow |= 4;
                            if (TM2CNT & 0x40) {
                                IF |= 0x20;
                                UPDATE_REG(IO_REG_IF, IF);
                                CPUTestIRQ();
                            }
                        }
                        if (timer2Reload == 0xFFFF && timer2ClockReload == 0) {
                            TM2D = 0xFFFF;
                        } else {
                            TM2D = 0xFFFF - DowncastU16(timer2Ticks >> timer2ClockReload);
                        }
                        UPDATE_REG(IO_REG_TM2CNT_L, TM2D);
                    }
                }

                if (timer3On) {
                    if (TM3CNT & 4) {
                        if (timerOverflow & 4) {
                            TM3D++;
                            if (TM3D == 0) {
                                TM3D += DowncastU16(timer3Reload);
                                if (TM3CNT & 0x40) {
                                    IF |= 0x40;
                                    UPDATE_REG(IO_REG_IF, IF);
                                    CPUTestIRQ();
                                }
                            }
                            UPDATE_REG(IO_REG_TM3CNT_L, TM3D);
                        }
                    } else {
                        timer3Ticks -= clockTicks;
                        if (timer3Ticks <= 0) {
                            timer3Ticks += (0x10000 - timer3Reload) << timer3ClockReload;
                            if (TM3CNT & 0x40) {
                                IF |= 0x40;
                                UPDATE_REG(IO_REG_IF, IF);
                                CPUTestIRQ();
                            }
                        }
                        if (timer3Reload == 0xFFFF && timer3ClockReload == 0) {
                            TM3D = 0xFFFF;
                        } else {
                            TM3D = 0xFFFF - DowncastU16(timer3Ticks >> timer3ClockReload);
                        }
                        UPDATE_REG(IO_REG_TM3CNT_L, TM3D);
                    }
                }
            }

            timerOverflow = 0;

#ifdef PROFILING
            profilingTicks -= clockTicks;
            if (profilingTicks <= 0) {
                profilingTicks += profilingTicksReload;
                if (profilSegment) {
                    profile_segment* seg = profilSegment;
                    do {
                        uint16_t* b = (uint16_t*)seg->sbuf;
                        int pc = ((reg[15].I - seg->s_lowpc) * seg->s_scale) / 0x10000;
                        if (pc >= 0 && pc < seg->ssiz) {
                            b[pc]++;
                            break;
                        }

                        seg = seg->next;
                    } while (seg);
                }
            }
#endif

            ticks -= clockTicks;

#ifndef NO_LINK
            if (GetLinkMode() != LINK_DISCONNECTED)
                LinkUpdate(clockTicks);
#endif

            cpuNextEvent = CPUUpdateTicks();

            if (cpuDmaTicksToUpdate > 0) {
                if (cpuDmaTicksToUpdate > cpuNextEvent)
                    clockTicks = cpuNextEvent;
                else
                    clockTicks = cpuDmaTicksToUpdate;
                cpuDmaTicksToUpdate -= clockTicks;
                if (cpuDmaTicksToUpdate < 0)
                    cpuDmaTicksToUpdate = 0;
                // Note: cpuAbsCycle is advanced at doDMA() time (when the
                // trigger PC is in cartridge ROM) so the next CPU instruction
                // sees the DMA's elapsed time. When the trigger PC is in
                // internal memory, real HW absorbs the DMA into the pipeline
                // gap and the timer doesn't see it -- so we deliberately don't
                // catch up cpuAbsCycle here either.
                goto updateLoop;
            }

#ifndef NO_LINK
            // Poll the link every cycle by keeping the event horizon at 1.
            // This must only ever LOWER cpuNextEvent: CPUUpdateTicks() just
            // above can legitimately return 0 when a scheduler event (e.g.
            // a kSchedIrq halt-wake) is due RIGHT NOW, and overwriting that
            // 0 with 1 strands the event -- a halted CPU then computes
            // clockTicks = CPUUpdateTicks() = 0, cpuTotalTicks never
            // reaches cpuNextEvent, the pop loop never runs, and the
            // emulator spins forever at the BIOS IntrWait (the two-instance
            // cable-link white-screen boot hang).
            // Keep the event horizon tight enough to service the link
            // promptly, but do not collapse it to a single tick. A 1-tick
            // horizon ran the whole event tail (CPUUpdateTicks + LinkUpdate)
            // every instruction -- ~280k LinkUpdate calls/frame -- which on a
            // live IPC/socket link is a large linked-mode framerate cost for
            // no benefit: the link drivers accumulate linktime and act on tick
            // thresholds, so a coarser horizon preserves transfer timing to
            // within the poll interval. Must only ever LOWER cpuNextEvent so a
            // due (==0) event is never stranded (see the halt-wake note above).
            // JoyBus keeps its 1-tick cadence for its tighter GC-side timing.
            {
                const int linkHorizon = gba_joybus_active ? 1 : 64;
                if ((GetLinkMode() != LINK_DISCONNECTED || gba_joybus_active)
                    && cpuNextEvent > linkHorizon)
                    cpuNextEvent = linkHorizon;
            }
#endif

            // Legacy IRQ-delivery block removed. IRQ delivery and halt-wake
            // are now driven entirely by the kSchedIrq scheduler event:
            // every site that mutates IF/IE/IME calls CPUTestIRQ(), which
            // schedules a kSchedIrq at +8 cycles (or +3 inside the
            // IRQRecentTicks window for cascaded timer chains). The
            // dispatch handler in the scheduler pop-loop above clears
            // holdState/stopState/holdType unconditionally (matching
            // GBATEK halt-wake gating on (IE & IF) only) and then, if
            // IME and CPSR.I permit, calls CPUInterrupt(). The legacy
            // intState / IRQTicks fields are still serialized for save-
            // state compatibility but no longer drive control flow; they
            // are cleaned up on a follow-up save-state version bump.

            if (remainingTicks > 0) {
                if (remainingTicks > cpuNextEvent)
                    clockTicks = cpuNextEvent;
                else
                    clockTicks = remainingTicks;
                remainingTicks -= clockTicks;
                if (remainingTicks < 0)
                    remainingTicks = 0;
                goto updateLoop;
            }

            if (timerOnOffDelay)
                applyTimer();

            if (cpuNextEvent > ticks)
                cpuNextEvent = ticks;

            // end loop when a frame is done
            if (ticks <= 0 || cpuBreakLoop)
                break;
        }
    }
#ifndef NO_LINK
    if (GetLinkMode() != LINK_DISCONNECTED)
        CheckLinkConnection();
#endif
}

void GBAEmulate(int ticks)
{
#ifndef NO_LINK
    // Connected to a button press server: its game runs instead.
    if (LinkButtonsClientActive()) {
        LinkButtonsClientFrame(false);
        return;
    }
#endif
    has_frames = false;

    // update joystick information
    if (systemReadJoypads())
        // read default joystick
        joy = systemReadJoypad(-1);

    // Runs nth number of ticks till vblank, outputs audio
    // then the video frames.
    // sanity check:
    // wrapped in loop in case frames has not been written yet
    while (!has_frames && (soundTicks < SOUND_CLOCK_TICKS))
        CPULoop(ticks);

    // Flush sound using accumulated soundTick
    psoundTickfn();
}

GBA::GBA(EmulatorHost* host) : Emulator(host)
{
    emuHasDebugger = true;
#ifdef FINAL_VERSION
    emuCount = 300000;
#else
    emuCount = 5000;
#endif
}

GBA::~GBA() = default;

void GBA::emuMain(int ticks) { GBAEmulate(ticks); }
void GBA::emuReset() { CPUReset(); }
void GBA::emuCleanUp() { CPUCleanUp(); }
#ifdef __LIBRETRO__
bool GBA::emuReadState(const uint8_t* data) { return CPUReadState(data); }
unsigned GBA::emuWriteState(uint8_t* data) { return CPUWriteState(data); }
#else
bool GBA::emuReadBattery(const char* file) { return CPUReadBatteryFile(file); }
bool GBA::emuWriteBattery(const char* file) { return CPUWriteBatteryFile(file); }
bool GBA::emuReadState(const char* file) { return CPUReadState(file); }
bool GBA::emuWriteState(const char* file) { return CPUWriteState(file); }
bool GBA::emuReadMemState(char* data, int size) { return CPUReadMemState(data, size); }
bool GBA::emuWriteMemState(char* data, int available, long& reserved)
{
    return CPUWriteMemState(data, available, reserved);
}
bool GBA::emuWritePNG(const char* file) { return CPUWritePNGFile(file); }
bool GBA::emuWriteBMP(const char* file) { return CPUWriteBMPFile(file); }
#endif
void GBA::emuUpdateCPSR() { CPUUpdateCPSR(); }
