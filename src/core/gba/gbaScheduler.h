// Minimal cycle-accurate event scheduler for the GBA core.
//
// Each scheduled event records the absolute cycle (relative to the start of
// the current emulation "epoch") at which it should fire. The CPU loop asks
// the scheduler how many cycles until the next event and runs instructions
// up to that point.
//
// Phase 1 of the scheduler refactor: this coexists with the legacy
// lcdTicks/timer0Ticks/SWITicks/IRQTicks decrement system. CPUUpdateTicks()
// takes min(existing_ticks, scheduler.nextDelta()), and the main loop pops
// expired scheduler events alongside the existing dispatch blocks. Later
// phases will migrate LCD/timers/IRQ to scheduler-native events.
//
// Events are identified by a small integer type (kSchedSio, ...). Only one
// instance of a given type can be pending at a time; scheduling re-queues.

#ifndef VBAM_CORE_GBA_GBASCHEDULER_H_
#define VBAM_CORE_GBA_GBASCHEDULER_H_

#include <cstddef>
#include <cstdint>

enum SchedulerEventType : uint32_t {
    kSchedSio            = 0,  // SIO transfer completion (Normal-8/32 internal)
    kSchedHblankIrqDelay = 1,  // Deferred HBlank IRQ raise. Real HW raises
                               // the HBlank IRQ ~1 cycle after the
                               // DISPSTAT.HBlank bit toggle (bus-arbitration
                               // latency from LCD edge to IRQ controller),
                               // so the scanline period in lcdTicks stays
                               // GBATEK-correct at 1008 + 224 = 1232 while
                               // the IRQ-to-IRQ measurement is 1233.
    kSchedIrq            = 2,  // ARM IRQ delivery (and halt-wake). Scheduled
                               // by CPUTestIRQ() whenever (IF & IE) becomes
                               // non-zero, with a delay matching real-hw
                               // ARM7TDMI exception entry: 8 cycles for a
                               // first-IRQ entry (bus-latency + pipeline
                               // fill), 3 cycles for a cascaded IRQ entry
                               // (handler returned with another IF bit
                               // already deliverable; bus-latency stage
                               // already paid for the prior IRQ -- the
                               // IRQRecentTicks countdown captures this
                               // window for ~130 cycles). The dispatch
                               // handler clears holdState UNCONDITIONALLY
                               // (halt-wake is gated only on (IF & IE)
                               // per GBATEK) and then, if IME and CPSR.I
                               // permit, calls CPUInterrupt() to enter
                               // the vector. Replaces the legacy
                               // intState/IRQTicks state machine and the
                               // end-of-CPULoop IRQ-delivery block.
    kSchedHdma           = 3,  // Deferred HBlank-DMA activation: hardware
                               // grants the DMA the bus a few cycles
                               // after the trigger; firing synchronously
                               // at the HBlank event
                               // put the transfer -- and its open-bus
                               // side effects -- 3 cycles early.
    kSchedVideoDma       = 4,  // DMA3 video-capture trigger, lines 2..161.
                               // Lazy, like kSchedHdma.
    // Reserved for later phases:
    // kSchedLcdHdraw, kSchedLcdHblank, kSchedLcdVblank,
    // kSchedTimer0..Timer3, kSchedSwi,
    kSchedCount          = 8   // upper bound of event-type values
};

// One GBA's pending events; each GBA object has one (GBA::gbaScheduler).
class GbaScheduler {
public:

// Reset the scheduler, dropping all pending events and zeroing the cycle
// counter. Call from CPUReset / CPULoadRomData.
void Reset();

// Advance the scheduler's internal time cursor by the given number of
// emulated cycles (the same "clockTicks" unit the CPU uses).
void AdvanceCycles(int32_t cycles);

// Schedule an event of the given type to fire `fromNow` cycles from the
// scheduler's current time. Re-scheduling the same type replaces the
// previous entry.
void Schedule(SchedulerEventType type, int32_t fromNow);

// Cancel any pending event of the given type. No-op if none pending.
void Cancel(SchedulerEventType type);

// True if an event of this specific type is pending. Companion to
// HasPending() (which is the any-type variant) and Cancel(type). Useful
// for "schedule unless already scheduled" callers that don't want a
// re-Schedule() to push the firing time back.
bool IsScheduled(SchedulerEventType type);

// True if at least one event is pending.
bool HasPending();

// Cycles until the next event fires (>= 0). Caller must have already
// checked HasPending(); returns INT32_MAX if nothing is scheduled.
int32_t NextDelta();

// Cycles until an event of this specific type fires; INT32_MAX if none
// pending. Used by the open-bus model to detect an HBlank-DMA bus grant
// landing inside the current instruction's span.
int32_t DeltaOf(SchedulerEventType type);

// NextDelta() excluding lazy event types (kSchedHdma, kSchedVideoDma): used for the CPU
// batch ceiling so the DMA bus grant does not quantize the instruction
// stream to itself.
int32_t NextDeltaClamping();

// Pop and return the next expired event type, advancing the "current"
// cursor to its firing time. Returns kSchedCount and leaves state
// unchanged if the next event is still in the future.
SchedulerEventType PopExpired();

// Save/restore state (for save-state compatibility). Returns the number
// of bytes written / expected.
size_t SaveStateSize();
void SaveState(void* buf);
void LoadState(const void* buf);


private:
    // Since there are only a handful of event types (bounded by kSchedCount)
    // and typical pending count is <= 4, a flat array keyed by type is simpler
    // and faster than a binary heap. A "slot" is either unused (active=false)
    // or holds the absolute cycle at which the event fires.
    struct Slot {
        bool    active;
        int64_t when;   // absolute cycle
    };

    Slot    g_slots[kSchedCount] = {};
    int64_t g_now = 0;  // current cycle cursor
};

#endif // VBAM_CORE_GBA_GBASCHEDULER_H_
