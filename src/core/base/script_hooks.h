// Cross-frontend script-hook trampolines.
//
// The emulator core invokes these from its memory-access fast paths
// when a hook is installed; the host frontend (wx and Qt Lua) points an
// emulator's at the dispatcher inside its scripting engine.

#ifndef VBAM_CORE_BASE_SCRIPT_HOOKS_H_
#define VBAM_CORE_BASE_SCRIPT_HOOKS_H_

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

// Read of `size` bytes (1, 2, or 4) at `addr`, with the value the CPU
// observes. Address is always a CPU-bus address: 0..0xFFFF on GB,
// 32-bit on GBA.
typedef void (*VbamScriptMemReadFn) (uint32_t addr, int size, uint32_t value);
typedef void (*VbamScriptMemWriteFn)(uint32_t addr, int size, uint32_t value);
typedef void (*VbamScriptMemExecFn) (uint32_t addr);

// The hooks and their "anyone listening?" flags, which the core checks
// first so that the no-script case is a single branch, are each emulator's
// (Emulator::g_vbam_script_*, core/base/system.h); the engine sets them.

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // VBAM_CORE_BASE_SCRIPT_HOOKS_H_
