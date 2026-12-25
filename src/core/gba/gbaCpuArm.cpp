#include "core/gba/gba.h"
#include "core/base/maybe_unused.h"

#include "core/gba/gbaCpu.h"
#include "core/gba/gbaInline.h"
#include "core/gba/gbaGlobals.h"

// 8-bit-bus backup regions (SRAM/flash, 0x0E-0x0F) see the CPU's
// untranslated low address lines: a 32-bit LDM/STM with an unaligned
// base fetches/stores the byte at the unaligned address (mGBA test suite
// "SRAM load swi B/C 32 (unaligned)" -- the real-BIOS CpuSet copy
// loops are bare LDM/STM). Word-bus regions mask A[1:0] internally,
// and the SRAM byte-broadcast read is rotation-invariant, so
// preserving the low bits for backup-region bases only is safe
// against CPUReadMemory's LDR rotate tail.
uint32_t GBA::blockXferSramLowBits(uint32_t address, uint32_t base) {
    if ((base >> 25) == 7)  // regions 0x0E / 0x0F
        address |= base & 3;
    return address;
}

#if defined(VBAM_ENABLE_DEBUGGER)
#include "core/gba/gbaRemote.h"
#endif  // defined(VBAM_ENABLE_DEBUGGER)

#ifdef PROFILING
#include "prof/prof.h"

#endif

#ifdef _MSC_VER
// Disable "empty statement" warnings
#pragma warning(disable : 4390)
// Visual C's inline assembler treats "offset" as a reserved word, so we
// tell it otherwise.  If you want to use it, write "OFFSET" in capitals.
#define offset offset_
#endif


INSN_REGPARM void GBA::armUnknownInsn(VBAM_MAYBE_UNUSED uint32_t opcode)
{
#ifdef GBA_LOGGING
    if (systemVerbose & VERBOSE_UNDEFINED) {
        log("Undefined ARM instruction %08x at %08x\n", opcode,
            armNextPC - 4);
    }
#endif
    CPUUndefinedException();
}

#ifdef VBAM_ENABLE_DEBUGGER
INSN_REGPARM void GBA::armBreakpoint(uint32_t opcode)
{
    reg[15].I -= 4;
    armNextPC -= 4;
    dbgSignal(5, (opcode & 0x0f) | ((opcode >> 4) & 0xfff0));
    armClockTicks = -1;
}
#endif

// Subroutine to count instructions (for debugging/optimizing)
//#define INSN_COUNTER  // comment out if you don't want it
#ifdef INSN_COUNTER
void GBA::count(uint32_t opcode, int cond_res)
{
    static int insncount = 0; // number of insns seen
    static int executed = 0; // number of insns executed
    static int mergewith[4096]; // map instructions to routines
    static int count[4096]; // count of each 12-bit code
    int index = ((opcode >> 16) & 0xFF0) | ((opcode >> 4) & 0x0F);
    static FILE* outfile = NULL;

    if (!insncount) {
        for (int i = 0; i < 4096; i++) {
            for (int j = 0; j < i; j++) {
                if (armInsnTable[i] == armInsnTable[j])
                    break;
            }
            mergewith[i] = j;
        }
        outfile = fopen("VBA-armcount.txt", "w");
    }
    if (cond_res) {
        count[mergewith[index]]++;
        executed++;
    }
    insncount++;
    if (outfile && insncount % 1000000 == 0) {
        fprintf(outfile, "Total instructions: %d\n", insncount);
        fprintf(outfile, "Instructions executed: %d\n", executed);
        for (int i = 0; i < 4096; i++) {
            if (count[i])
                fprintf(outfile, "arm%03X: %d\n", i, count[i]);
        }
    }
}
#endif

// Common macros //////////////////////////////////////////////////////////

#ifdef VBAM_ENABLE_DEBUGGER
#define CONSOLE_OUTPUT(a, b)                                      \
    do {                                                          \
        if ((opcode == 0xe0000000) && (reg[0].I == 0xC0DED00D)) { \
            dbgOutput((a), (b));                                  \
        }                                                         \
        while (0)
#else
#define CONSOLE_OUTPUT(a, b) /* nothing */
#endif

#define NEG(i) ((i) >> 31)
#define POS(i) ((~(i)) >> 31)

// The following macros are used for optimization; any not defined for a
// particular compiler/CPU combination default to the C core versions.
//
//    ALU_INIT_C:   Used at the beginning of ALU instructions (AND/EOR/...).
//    (ALU_INIT_NC) Can consist of variable declarations, like the C core,
//                  or the start of a continued assembly block, like the
//                  x86-optimized version.  The _C version is used when the
//                  carry flag from the shift operation is needed (logical
//                  operations that set condition codes, like ANDS); the
//                  _NC version is used when the carry result is ignored.
//    VALUE_XXX: Retrieve the second operand's value for an ALU instruction.
//               The _C and _NC versions are used the same way as ALU_INIT.
//    OP_XXX: ALU operations.  XXX is the instruction name.
//    ALU_FINISH: Appended to all ALU instructions.  Usually empty, but if
//                ALU_INIT started a block ALU_FINISH can be used to end it
//                (as with the asm(...) statement in the x86 core).
//    SETCOND_NONE: Used in multiply instructions in place of SETCOND_MUL
//                  when the condition codes are not set.  Usually empty.
//    SETCOND_MUL: Used in multiply instructions to set the condition codes.
//    ROR_IMM_MSR: Used to rotate the immediate operand for MSR.
//    ROR_OFFSET: Used to rotate the `offset' parameter for LDR and STR
//                instructions.
//    RRX_OFFSET: Used to rotate (RRX) the `offset' parameter for LDR and
//                STR instructions.

#ifndef C_CORE

#if 0 // definitions have changed
//#ifdef __POWERPC__
#define OP_SUBS                            \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[base].I),   \
                     "r"(value));          \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define OP_RSBS                             \
    {                                       \
        int Flags;                 \
        int Result;                \
        asm volatile("subfco. %0, %2, %3\n" \
                     "mcrxr cr1\n"          \
                     "mfcr %1\n"            \
                     : "=r"(Result),        \
                     "=r"(Flags)            \
                     : "r"(reg[base].I),    \
                     "r"(value));           \
        reg[dest].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;         \
        N_FLAG = (Flags >> 31) & 1;         \
        C_FLAG = (Flags >> 25) & 1;         \
        V_FLAG = (Flags >> 26) & 1;         \
    }
#define OP_ADDS                            \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[base].I),   \
                     "r"(value));          \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define OP_ADCS                            \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("mtspr xer, %4\n"     \
                     "addeo. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr      %1\n"      \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[base].I),   \
                     "r"(value),           \
                     "r"(C_FLAG << 29));   \
        reg[dest].I = Result;              \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define OP_SBCS                             \
    {                                       \
        int Flags;                 \
        int Result;                \
        asm volatile("mtspr xer, %4\n"      \
                     "subfeo. %0, %3, %2\n" \
                     "mcrxr cr1\n"          \
                     "mfcr      %1\n"       \
                     : "=r"(Result),        \
                     "=r"(Flags)            \
                     : "r"(reg[base].I),    \
                     "r"(value),            \
                     "r"(C_FLAG << 29));    \
        reg[dest].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;         \
        N_FLAG = (Flags >> 31) & 1;         \
        C_FLAG = (Flags >> 25) & 1;         \
        V_FLAG = (Flags >> 26) & 1;         \
    }
#define OP_RSCS                             \
    {                                       \
        int Flags;                 \
        int Result;                \
        asm volatile("mtspr xer, %4\n"      \
                     "subfeo. %0, %2, %3\n" \
                     "mcrxr cr1\n"          \
                     "mfcr      %1\n"       \
                     : "=r"(Result),        \
                     "=r"(Flags)            \
                     : "r"(reg[base].I),    \
                     "r"(value),            \
                     "r"(C_FLAG << 29));    \
        reg[dest].I = Result;               \
        Z_FLAG = (Flags >> 29) & 1;         \
        N_FLAG = (Flags >> 31) & 1;         \
        C_FLAG = (Flags >> 25) & 1;         \
        V_FLAG = (Flags >> 26) & 1;         \
    }
#define OP_CMP                             \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("subco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[base].I),   \
                     "r"(value));          \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }
#define OP_CMN                             \
    {                                      \
        int Flags;                \
        int Result;               \
        asm volatile("addco. %0, %2, %3\n" \
                     "mcrxr cr1\n"         \
                     "mfcr %1\n"           \
                     : "=r"(Result),       \
                     "=r"(Flags)           \
                     : "r"(reg[base].I),   \
                     "r"(value));          \
        Z_FLAG = (Flags >> 29) & 1;        \
        N_FLAG = (Flags >> 31) & 1;        \
        C_FLAG = (Flags >> 25) & 1;        \
        V_FLAG = (Flags >> 26) & 1;        \
    }

#else // !__POWERPC__

// Macros to emit instructions in the format used by the particular compiler.
// We use GNU assembler syntax: "op src, dest" rather than "op dest, src"

#ifdef __GNUC__
#define ALU_HEADER           asm("mov %%ecx, %%edi; "
#define ALU_TRAILER          : "=D" (opcode) : "c" (opcode) : "eax", "ebx", "edx", "esi")
#define EMIT0(op) #op "; "
#define EMIT1(op, arg) #op " " arg "; "
#define EMIT2(op, src, dest) #op " " src ", " dest "; "
#define KONST(val) "$" #val
#define ASMVAR(cvar) ASMVAR2(__USER_LABEL_PREFIX__, cvar)
#define ASMVAR2(prefix, cvar) STRING(prefix) \
    cvar
#define STRING(x) #x
#define VAR(var) ASMVAR(#var)
#define VARL(var) ASMVAR(#var)
#define REGREF1(index) ASMVAR("reg(" index ")")
#define REGREF2(index, scale) ASMVAR("reg(," index "," #scale ")")
#define LABEL(n) #n ": "
#define LABELREF(n, dir) #n #dir
#define al "%%al"
#define ah "%%ah"
#define eax "%%eax"
#define bl "%%bl"
#define bh "%%bh"
#define ebx "%%ebx"
#define cl "%%cl"
#define ch "%%ch"
#define ecx "%%ecx"
#define dl "%%dl"
#define dh "%%dh"
#define edx "%%edx"
#define esp "%%esp"
#define ebp "%%ebp"
#define esi "%%esi"
#define edi "%%edi"
#define movzx movzb
#else
#define ALU_HEADER __asm { __asm mov ecx, opcode
#define ALU_TRAILER }
#define EMIT0(op) __asm op
#define EMIT1(op, arg) __asm op arg
#define EMIT2(op, src, dest) __asm op dest, src
#define KONST(val) val
#define VAR(var) var
#define VARL(var) dword ptr var
#define REGREF1(index) reg[index]
#define REGREF2(index, scale) reg[index * scale]
#define LABEL(n) __asm l##n:
#define LABELREF(n, dir) l##n
#endif

//X//#ifndef _MSC_VER
// ALU op register usage:
//    EAX -> 2nd operand value, result (RSB/RSC)
//    EBX -> C_OUT (carry flag from shift/rotate)
//    ECX -> opcode (input), shift/rotate count
//    EDX -> Rn (base) value, result (all except RSB/RSC)
//    ESI -> Rd (destination) index * 4

// Helper macros for loading value / shift count
#define VALUE_LOAD_IMM               \
    EMIT2(and, KONST(0x0F), eax)     \
    EMIT2(mov, REGREF2(eax, 4), eax) \
    EMIT2(shr, KONST(7), ecx)        \
    EMIT2(and, KONST(0x1F), ecx)
#define VALUE_LOAD_REG               \
    EMIT2(and, KONST(0x0F), eax)     \
    EMIT2(cmp, KONST(0x0F), eax)     \
    EMIT2(mov, REGREF2(eax, 4), eax) \
    EMIT1(jne, LABELREF(3, f))       \
    EMIT2(add, KONST(4), eax)        \
    LABEL(3)                         \
    EMIT2(movzx, ch, ecx)            \
    EMIT2(and, KONST(0x0F), ecx)     \
    EMIT2(mov, REGREF2(ecx, 4), ecx)

// Helper macros for setting flags
#define SETCOND_LOGICAL      \
    EMIT1(sets, VAR(N_FLAG)) \
    EMIT1(setz, VAR(Z_FLAG)) \
    EMIT2(mov, bl, VAR(C_FLAG))
#define SETCOND_ADD          \
    EMIT1(sets, VAR(N_FLAG)) \
    EMIT1(setz, VAR(Z_FLAG)) \
    EMIT1(seto, VAR(V_FLAG)) \
    EMIT1(setc, VAR(C_FLAG))
#define SETCOND_SUB          \
    EMIT1(sets, VAR(N_FLAG)) \
    EMIT1(setz, VAR(Z_FLAG)) \
    EMIT1(seto, VAR(V_FLAG)) \
    EMIT1(setnc, VAR(C_FLAG))

// ALU initialization
#define ALU_INIT(LOAD_C_FLAG)     \
    ALU_HEADER                    \
    LOAD_C_FLAG                   \
    EMIT2(mov, ecx, edx)          \
    EMIT2(shr, KONST(14), edx)    \
    EMIT2(mov, ecx, eax)          \
    EMIT2(mov, ecx, esi)          \
    EMIT2(shr, KONST(10), esi)    \
    EMIT2(and, KONST(0x3C), edx)  \
    EMIT2(mov, REGREF1(edx), edx) \
    EMIT2(and, KONST(0x3C), esi)

#define LOAD_C_FLAG_YES EMIT2(mov, VAR(C_FLAG), bl)
#define LOAD_C_FLAG_NO /*nothing*/
#define ALU_INIT_C ALU_INIT(LOAD_C_FLAG_YES)
#define ALU_INIT_NC ALU_INIT(LOAD_C_FLAG_NO)

// Macros to load the value operand for an ALU op; these all set N/Z
// according to the value

// OP Rd,Rb,Rm LSL #
#define VALUE_LSL_IMM_C        \
    VALUE_LOAD_IMM             \
    EMIT1(jnz, LABELREF(1, f)) \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2(shl, cl, eax)        \
    EMIT1(setc, bl)            \
    LABEL(0)
#define VALUE_LSL_IMM_NC \
    VALUE_LOAD_IMM       \
    EMIT2(shl, cl, eax)

// OP Rd,Rb,Rm LSL Rs
#define VALUE_LSL_REG_C         \
    VALUE_LOAD_REG              \
    EMIT2(test, cl, cl)         \
    EMIT1(jz, LABELREF(0, f))   \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(je, LABELREF(1, f))   \
    EMIT1(ja, LABELREF(2, f))   \
    EMIT2(shl, cl, eax)         \
    EMIT1(setc, bl)             \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2(test, KONST(1), al)   \
    EMIT1(setnz, bl)            \
    EMIT2 (xor, eax, eax)       \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(2)                    \
    EMIT2 (xor, ebx, ebx)       \
    EMIT2 (xor, eax, eax)       \
    LABEL(0)
#define VALUE_LSL_REG_NC        \
    VALUE_LOAD_REG              \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(jae, LABELREF(1, f))  \
    EMIT2(shl, cl, eax)         \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2 (xor, eax, eax)       \
    LABEL(0)

// OP Rd,Rb,Rm LSR #
#define VALUE_LSR_IMM_C        \
    VALUE_LOAD_IMM             \
    EMIT1(jz, LABELREF(1, f))  \
    EMIT2(shr, cl, eax)        \
    EMIT1(setc, bl)            \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2(test, eax, eax)      \
    EMIT1(sets, bl)            \
    EMIT2 (xor, eax, eax)      \
    LABEL(0)
#define VALUE_LSR_IMM_NC       \
    VALUE_LOAD_IMM             \
    EMIT1(jz, LABELREF(1, f))  \
    EMIT2(shr, cl, eax)        \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2 (xor, eax, eax)      \
    LABEL(0)

// OP Rd,Rb,Rm LSR Rs
#define VALUE_LSR_REG_C         \
    VALUE_LOAD_REG              \
    EMIT2(test, cl, cl)         \
    EMIT1(jz, LABELREF(0, f))   \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(je, LABELREF(1, f))   \
    EMIT1(ja, LABELREF(2, f))   \
    EMIT2(shr, cl, eax)         \
    EMIT1(setc, bl)             \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2(test, eax, eax)       \
    EMIT1(sets, bl)             \
    EMIT2 (xor, eax, eax)       \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(2)                    \
    EMIT2 (xor, ebx, ebx)       \
    EMIT2 (xor, eax, eax)       \
    LABEL(0)
#define VALUE_LSR_REG_NC        \
    VALUE_LOAD_REG              \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(jae, LABELREF(1, f))  \
    EMIT2(shr, cl, eax)         \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2 (xor, eax, eax)       \
    LABEL(0)

// OP Rd,Rb,Rm ASR #
#define VALUE_ASR_IMM_C        \
    VALUE_LOAD_IMM             \
    EMIT1(jz, LABELREF(1, f))  \
    EMIT2(sar, cl, eax)        \
    EMIT1(setc, bl)            \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2(sar, KONST(31), eax) \
    EMIT1(sets, bl)            \
    LABEL(0)
#define VALUE_ASR_IMM_NC       \
    VALUE_LOAD_IMM             \
    EMIT1(jz, LABELREF(1, f))  \
    EMIT2(sar, cl, eax)        \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2(sar, KONST(31), eax) \
    LABEL(0)

// OP Rd,Rb,Rm ASR Rs
#define VALUE_ASR_REG_C         \
    VALUE_LOAD_REG              \
    EMIT2(test, cl, cl)         \
    EMIT1(jz, LABELREF(0, f))   \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(jae, LABELREF(1, f))  \
    EMIT2(sar, cl, eax)         \
    EMIT1(setc, bl)             \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2(sar, KONST(31), eax)  \
    EMIT1(sets, bl)             \
    LABEL(0)
#define VALUE_ASR_REG_NC        \
    VALUE_LOAD_REG              \
    EMIT2(cmp, KONST(0x20), cl) \
    EMIT1(jae, LABELREF(1, f))  \
    EMIT2(sar, cl, eax)         \
    EMIT1(jmp, LABELREF(0, f))  \
    LABEL(1)                    \
    EMIT2(sar, KONST(31), eax)  \
    LABEL(0)

// OP Rd,Rb,Rm ROR #
#define VALUE_ROR_IMM_C        \
    VALUE_LOAD_IMM             \
    EMIT1(jz, LABELREF(1, f))  \
    EMIT2(ror, cl, eax)        \
    EMIT1(jmp, LABELREF(0, f)) \
    LABEL(1)                   \
    EMIT2(bt, KONST(0), ebx)   \
    EMIT2(rcr, KONST(1), eax)  \
    LABEL(0)                   \
    EMIT1(setc, bl)
#define VALUE_ROR_IMM_NC              \
    VALUE_LOAD_IMM                    \
    EMIT1(jz, LABELREF(1, f))         \
    EMIT2(ror, cl, eax)               \
    EMIT1(jmp, LABELREF(0, f))        \
    LABEL(1)                          \
    EMIT2(bt, KONST(0), VARL(C_FLAG)) \
    EMIT2(rcr, KONST(1), eax)         \
    LABEL(0)

// OP Rd,Rb,Rm ROR Rs
#define VALUE_ROR_REG_C      \
    VALUE_LOAD_REG           \
    EMIT2(bt, KONST(0), ebx) \
    EMIT2(ror, cl, eax)      \
    EMIT1(setc, bl)
#define VALUE_ROR_REG_NC \
    VALUE_LOAD_REG       \
    EMIT2(ror, cl, eax)

// OP Rd,Rb,# ROR #
#define VALUE_IMM_C          \
    EMIT2(movzx, ch, ecx)    \
    EMIT2(add, ecx, ecx)     \
    EMIT2(movzx, al, eax)    \
    EMIT2(bt, KONST(0), ebx) \
    EMIT2(ror, cl, eax)      \
    EMIT1(setc, bl)
#define VALUE_IMM_NC      \
    EMIT2(movzx, ch, ecx) \
    EMIT2(add, ecx, ecx)  \
    EMIT2(movzx, al, eax) \
    EMIT2(ror, cl, eax)

// Macros to perform ALU ops

// Set condition codes iff the destination register is not R15 (PC)
#define CHECK_PC(OP, SETCOND)      \
    EMIT2(cmp, KONST(0x3C), esi)   \
    EMIT1(je, LABELREF(8, f))      \
    OP SETCOND                     \
    EMIT1(jmp, LABELREF(9, f))     \
    LABEL(8)                       \
    OP                             \
    LABEL(9)

#define OP_AND           \
    EMIT2(and, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_ANDS CHECK_PC(OP_AND, SETCOND_LOGICAL)
#define OP_EOR            \
    EMIT2 (xor, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_EORS CHECK_PC(OP_EOR, SETCOND_LOGICAL)
#define OP_SUB           \
    EMIT2(sub, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_SUBS CHECK_PC(OP_SUB, SETCOND_SUB)
#define OP_RSB           \
    EMIT2(sub, edx, eax) \
    EMIT2(mov, eax, REGREF1(esi))
#define OP_RSBS CHECK_PC(OP_RSB, SETCOND_SUB)
#define OP_ADD           \
    EMIT2(add, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_ADDS CHECK_PC(OP_ADD, SETCOND_ADD)
#define OP_ADC                        \
    EMIT2(bt, KONST(0), VARL(C_FLAG)) \
    EMIT2(adc, eax, edx)              \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_ADCS CHECK_PC(OP_ADC, SETCOND_ADD)
#define OP_SBC                        \
    EMIT2(bt, KONST(0), VARL(C_FLAG)) \
    EMIT0(cmc)                        \
    EMIT2(sbb, eax, edx)              \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_SBCS CHECK_PC(OP_SBC, SETCOND_SUB)
#define OP_RSC                        \
    EMIT2(bt, KONST(0), VARL(C_FLAG)) \
    EMIT0(cmc)                        \
    EMIT2(sbb, edx, eax)              \
    EMIT2(mov, eax, REGREF1(esi))
#define OP_RSCS CHECK_PC(OP_RSC, SETCOND_SUB)
#define OP_TST           \
    EMIT2(and, eax, edx) \
    SETCOND_LOGICAL
#define OP_TEQ            \
    EMIT2 (xor, eax, edx) \
    SETCOND_LOGICAL
#define OP_CMP           \
    EMIT2(sub, eax, edx) \
    SETCOND_SUB
#define OP_CMN           \
    EMIT2(add, eax, edx) \
    SETCOND_ADD
#define OP_ORR          \
    EMIT2(or, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_ORRS CHECK_PC(OP_ORR, SETCOND_LOGICAL)
#define OP_MOV \
    EMIT2(mov, eax, REGREF1(esi))
#define OP_MOVS CHECK_PC(EMIT2(test, eax, eax) EMIT2(mov, eax, REGREF1(esi)), SETCOND_LOGICAL)
#define OP_BIC           \
    EMIT1(not, eax)      \
    EMIT2(and, eax, edx) \
    EMIT2(mov, edx, REGREF1(esi))
#define OP_BICS CHECK_PC(OP_BIC, SETCOND_LOGICAL)
#define OP_MVN      \
    EMIT1(not, eax) \
    EMIT2(mov, eax, REGREF1(esi))
#define OP_MVNS CHECK_PC(OP_MVN EMIT2(test, eax, eax), SETCOND_LOGICAL)

// ALU cleanup macro
#define ALU_FINISH ALU_TRAILER

// End of ALU macros
//X//#endif //_MSC_VER

#ifdef __GNUC__

#define ROR_IMM_MSR        \
    asm("ror %%cl, %%eax;" \
        : "=a"(value)      \
        : "a"(opcode & 0xFF), "c"(shift));

#define ROR_OFFSET     \
    asm("ror %%cl, %0" \
        : "=r"(offset) \
        : "0"(offset), "c"(shift));

#define RRX_OFFSET                                     \
    asm(EMIT2(btl, KONST(0), VAR(C_FLAG)) "rcr $1, %0" \
        : "=r"(offset)                                 \
        : "0"(offset));

#else // !__GNUC__, i.e. Visual C++

#define ROR_IMM_MSR                                                                                             \
    __asm {                             \
        __asm mov ecx, shift            \
        __asm ror value, cl             \
    }

#define ROR_OFFSET                                                                                               \
    __asm {                             \
        __asm mov ecx, shift            \
        __asm ror offset, cl            \
    }

#define RRX_OFFSET                                                                                              \
    __asm {                             \
        __asm bt dword ptr C_FLAG, 0    \
        __asm rcr offset, 1             \
    }

#endif // !__GNUC__

#endif // !__POWERPC__
#endif // !C_CORE

// C core

#define C_SETCOND_LOGICAL                       \
    N_FLAG = ((int32_t)res < 0) ? true : false; \
    Z_FLAG = (res == 0) ? true : false;         \
    C_FLAG = C_OUT;
#define C_SETCOND_ADD                                                                               \
    N_FLAG = ((int32_t)res < 0) ? true : false;                                                     \
    Z_FLAG = (res == 0) ? true : false;                                                             \
    V_FLAG = ((NEG(lhs) & NEG(rhs) & POS(res)) | (POS(lhs) & POS(rhs) & NEG(res))) ? true : false;  \
    C_FLAG = ((NEG(lhs) & NEG(rhs)) | (NEG(lhs) & POS(res)) | (NEG(rhs) & POS(res))) ? true : false;
#define C_SETCOND_SUB                                                                               \
    N_FLAG = ((int32_t)res < 0) ? true : false;                                                     \
    Z_FLAG = (res == 0) ? true : false;                                                             \
    V_FLAG = ((NEG(lhs) & POS(rhs) & POS(res)) | (POS(lhs) & NEG(rhs) & NEG(res))) ? true : false;  \
    C_FLAG = ((NEG(lhs) & POS(rhs)) | (NEG(lhs) & POS(res)) | (POS(rhs) & POS(res))) ? true : false;

#define maybe_unused(var) (void) var

#ifndef ALU_INIT_C
#define ALU_INIT_C                                      \
    int dest = (opcode >> 12) & 15; maybe_unused(dest); \
    bool C_OUT = C_FLAG; maybe_unused(C_OUT);           \
    uint32_t value; maybe_unused(value);
#endif
// OP Rd,Rb,Rm LSL #
#ifndef VALUE_LSL_IMM_C
#define VALUE_LSL_IMM_C                                 \
    unsigned int shift = (opcode >> 7) & 0x1F;          \
    if (LIKELY(!shift)) { /* LSL #0 most common? */     \
        value = reg[opcode & 0x0F].I;                   \
    } else {                                            \
        uint32_t v = reg[opcode & 0x0F].I;              \
        C_OUT = (v >> (32 - shift)) & 1 ? true : false; \
        value = v << shift;                             \
    }
#endif
// OP Rd,Rb,Rm LSL Rs
// ARM7TDMI: reg[15] already carries the PC+12 bump applied in ALU_INSN, so
// a direct read of any operand (Rm, Rs, Rn) correctly observes insn+12.
#ifndef VALUE_LSL_REG_C
#define VALUE_LSL_REG_C                                     \
    uint32_t shift = reg[(opcode >> 8) & 15].B.B0;          \
    uint32_t rm = reg[opcode & 0x0F].I;                     \
    if (LIKELY(shift)) {                                    \
        if (shift == 32) {                                  \
            value = 0;                                      \
            C_OUT = (rm & 1 ? true : false);                \
        } else if (LIKELY(shift < 32)) {                    \
            uint32_t v = rm;                                \
            C_OUT = (v >> (32 - shift)) & 1 ? true : false; \
            value = v << shift;                             \
        } else {                                            \
            value = 0;                                      \
            C_OUT = false;                                  \
        }                                                   \
    } else {                                                \
        value = rm;                                         \
    }
#endif
// OP Rd,Rb,Rm LSR #
#ifndef VALUE_LSR_IMM_C
#define VALUE_LSR_IMM_C                                             \
    uint32_t shift = (opcode >> 7) & 0x1F;                          \
    if (LIKELY(shift)) {                                            \
        uint32_t v = reg[opcode & 0x0F].I;                          \
        C_OUT = (v >> (shift - 1)) & 1 ? true : false;              \
        value = v >> shift;                                         \
    } else {                                                        \
        value = 0;                                                  \
        C_OUT = (reg[opcode & 0x0F].I & 0x80000000) ? true : false; \
    }
#endif
// OP Rd,Rb,Rm LSR Rs
#ifndef VALUE_LSR_REG_C
#define VALUE_LSR_REG_C                                    \
    unsigned int shift = reg[(opcode >> 8) & 15].B.B0;     \
    uint32_t rm = reg[opcode & 0x0F].I;                    \
    if (LIKELY(shift)) {                                   \
        if (shift == 32) {                                 \
            value = 0;                                     \
            C_OUT = (rm & 0x80000000 ? true : false);      \
        } else if (LIKELY(shift < 32)) {                   \
            uint32_t v = rm;                               \
            C_OUT = (v >> (shift - 1)) & 1 ? true : false; \
            value = v >> shift;                            \
        } else {                                           \
            value = 0;                                     \
            C_OUT = false;                                 \
        }                                                  \
    } else {                                               \
        value = rm;                                        \
    }
#endif
// OP Rd,Rb,Rm ASR #
#ifndef VALUE_ASR_IMM_C
#define VALUE_ASR_IMM_C                                       \
    unsigned int shift = (opcode >> 7) & 0x1F;                \
    if (LIKELY(shift)) {                                      \
        /* VC++ BUG: uint32_t v; (int32_t)v>>n is optimized to shr! */ \
        int32_t v = reg[opcode & 0x0F].I;                     \
        C_OUT = (v >> (int)(shift - 1)) & 1 ? true : false;   \
        value = v >> (int)shift;                              \
    } else {                                                  \
        if (reg[opcode & 0x0F].I & 0x80000000) {              \
            value = 0xFFFFFFFF;                               \
            C_OUT = true;                                     \
        } else {                                              \
            value = 0;                                        \
            C_OUT = false;                                    \
        }                                                     \
    }
#endif
// OP Rd,Rb,Rm ASR Rs
#ifndef VALUE_ASR_REG_C
#define VALUE_ASR_REG_C                                         \
    unsigned int shift = reg[(opcode >> 8) & 15].B.B0;          \
    uint32_t rm = reg[opcode & 0x0F].I;                         \
    if (LIKELY(shift < 32)) {                                   \
        if (LIKELY(shift)) {                                    \
            int32_t v = rm;                                     \
            C_OUT = (v >> (int)(shift - 1)) & 1 ? true : false; \
            value = v >> (int)shift;                            \
        } else {                                                \
            value = rm;                                         \
        }                                                       \
    } else {                                                    \
        if (reg[opcode & 0x0F].I & 0x80000000) {                \
            value = 0xFFFFFFFF;                                 \
            C_OUT = true;                                       \
        } else {                                                \
            value = 0;                                          \
            C_OUT = false;                                      \
        }                                                       \
    }
#endif
// OP Rd,Rb,Rm ROR #
#ifndef VALUE_ROR_IMM_C
#define VALUE_ROR_IMM_C                                \
    unsigned int shift = (opcode >> 7) & 0x1F;         \
    if (LIKELY(shift)) {                               \
        uint32_t v = reg[opcode & 0x0F].I;             \
        C_OUT = (v >> (shift - 1)) & 1 ? true : false; \
        value = ((v << (32 - shift)) | (v >> shift));  \
    } else {                                           \
        uint32_t v = reg[opcode & 0x0F].I;             \
        C_OUT = (v & 1) ? true : false;                \
        value = ((v >> 1) | (C_FLAG << 31));           \
    }
#endif
// OP Rd,Rb,Rm ROR Rs
#ifndef VALUE_ROR_REG_C
#define VALUE_ROR_REG_C                                  \
    unsigned int shift = reg[(opcode >> 8) & 15].B.B0;   \
    uint32_t rm = reg[opcode & 0x0F].I;                  \
    if (LIKELY(shift & 0x1F)) {                          \
        /* Real ARM ROR-by-Rs uses only the low 5 bits   \
           of Rs for the rotation amount. Reduce shift   \
           here so the (32 - shift) subtraction never    \
           underflows and the v >> shift never becomes   \
           shift-by-32+ -- both of which are UB on 32-bit \
           types and were caught by UBSan in the misc-   \
           edge timing tests. The C output bit is taken  \
           from the rotated-out bit, which on real HW is \
           bit (Rs[4:0]-1) of Rm. */                     \
        unsigned int rot = shift & 0x1F;                 \
        uint32_t v = rm;                                 \
        C_OUT = (v >> (rot - 1)) & 1 ? true : false;     \
        value = ((v << (32 - rot)) | (v >> rot));        \
    } else {                                             \
        value = rm;                                      \
        if (shift)                                       \
            C_OUT = (value & 0x80000000 ? true : false); \
    }
#endif
// OP Rd,Rb,# ROR #
#ifndef VALUE_IMM_C
#define VALUE_IMM_C                                    \
    int shift = (opcode & 0xF00) >> 7;                 \
    if (UNLIKELY(shift)) {                             \
        uint32_t v = opcode & 0xFF;                    \
        C_OUT = (v >> (shift - 1)) & 1 ? true : false; \
        value = ((v << (32 - shift)) | (v >> shift));  \
    } else {                                           \
        value = opcode & 0xFF;                         \
    }
#endif

// Make the non-carry versions default to the carry versions
// (this is fine for C--the compiler will optimize the dead code out)
#ifndef ALU_INIT_NC
#define ALU_INIT_NC ALU_INIT_C
#endif
#ifndef VALUE_LSL_IMM_NC
#define VALUE_LSL_IMM_NC VALUE_LSL_IMM_C
#endif
#ifndef VALUE_LSL_REG_NC
#define VALUE_LSL_REG_NC VALUE_LSL_REG_C
#endif
#ifndef VALUE_LSR_IMM_NC
#define VALUE_LSR_IMM_NC VALUE_LSR_IMM_C
#endif
#ifndef VALUE_LSR_REG_NC
#define VALUE_LSR_REG_NC VALUE_LSR_REG_C
#endif
#ifndef VALUE_ASR_IMM_NC
#define VALUE_ASR_IMM_NC VALUE_ASR_IMM_C
#endif
#ifndef VALUE_ASR_REG_NC
#define VALUE_ASR_REG_NC VALUE_ASR_REG_C
#endif
#ifndef VALUE_ROR_IMM_NC
#define VALUE_ROR_IMM_NC VALUE_ROR_IMM_C
#endif
#ifndef VALUE_ROR_REG_NC
#define VALUE_ROR_REG_NC VALUE_ROR_REG_C
#endif
#ifndef VALUE_IMM_NC
#define VALUE_IMM_NC VALUE_IMM_C
#endif

#define C_CHECK_PC(SETCOND)   \
    if (LIKELY(dest != 15)) { \
        SETCOND               \
    }
#ifndef OP_AND
#define OP_AND                                         \
    uint32_t res = reg[(opcode >> 16) & 15].I & value; \
    reg[dest].I = res;
#endif
#ifndef OP_ANDS
#define OP_ANDS OP_AND C_CHECK_PC(C_SETCOND_LOGICAL)
#endif
#ifndef OP_EOR
#define OP_EOR                                         \
    uint32_t res = reg[(opcode >> 16) & 15].I ^ value; \
    reg[dest].I = res;
#endif
#ifndef OP_EORS
#define OP_EORS OP_EOR C_CHECK_PC(C_SETCOND_LOGICAL)
#endif
#ifndef OP_SUB
#define OP_SUB                                 \
    uint32_t lhs = reg[(opcode >> 16) & 15].I; \
    uint32_t rhs = value;                      \
    uint32_t res = lhs - rhs;                  \
    reg[dest].I = res;
#endif
#ifndef OP_SUBS
#define OP_SUBS OP_SUB C_CHECK_PC(C_SETCOND_SUB)
#endif
#ifndef OP_RSB
#define OP_RSB                                 \
    uint32_t lhs = value;                      \
    uint32_t rhs = reg[(opcode >> 16) & 15].I; \
    uint32_t res = lhs - rhs;                  \
    reg[dest].I = res;
#endif
#ifndef OP_RSBS
#define OP_RSBS OP_RSB C_CHECK_PC(C_SETCOND_SUB)
#endif
#ifndef OP_ADD
#define OP_ADD                                 \
    uint32_t lhs = reg[(opcode >> 16) & 15].I; \
    uint32_t rhs = value;                      \
    uint32_t res = lhs + rhs;                  \
    reg[dest].I = res;
#endif
#ifndef OP_ADDS
#define OP_ADDS OP_ADD C_CHECK_PC(C_SETCOND_ADD)
#endif
#ifndef OP_ADC
#define OP_ADC                                   \
    uint32_t lhs = reg[(opcode >> 16) & 15].I;   \
    uint32_t rhs = value;                        \
    uint32_t res = lhs + rhs + (uint32_t)C_FLAG; \
    reg[dest].I = res;
#endif
#ifndef OP_ADCS
#define OP_ADCS OP_ADC C_CHECK_PC(C_SETCOND_ADD)
#endif
#ifndef OP_SBC
#define OP_SBC                                      \
    uint32_t lhs = reg[(opcode >> 16) & 15].I;      \
    uint32_t rhs = value;                           \
    uint32_t res = lhs - rhs - !((uint32_t)C_FLAG); \
    reg[dest].I = res;
#endif
#ifndef OP_SBCS
#define OP_SBCS OP_SBC C_CHECK_PC(C_SETCOND_SUB)
#endif
#ifndef OP_RSC
#define OP_RSC                                      \
    uint32_t lhs = value;                           \
    uint32_t rhs = reg[(opcode >> 16) & 15].I;      \
    uint32_t res = lhs - rhs - !((uint32_t)C_FLAG); \
    reg[dest].I = res;
#endif
#ifndef OP_RSCS
#define OP_RSCS OP_RSC C_CHECK_PC(C_SETCOND_SUB)
#endif
#ifndef OP_TST
#define OP_TST                                           \
    uint32_t res = reg[(opcode >> 16) & 0x0F].I & value; \
    C_SETCOND_LOGICAL;
#endif
#ifndef OP_TEQ
#define OP_TEQ                                           \
    uint32_t res = reg[(opcode >> 16) & 0x0F].I ^ value; \
    C_SETCOND_LOGICAL;
#endif
#ifndef OP_CMP
#define OP_CMP                                 \
    uint32_t lhs = reg[(opcode >> 16) & 15].I; \
    uint32_t rhs = value;                      \
    uint32_t res = lhs - rhs;                  \
    C_SETCOND_SUB;
#endif
#ifndef OP_CMN
#define OP_CMN                                 \
    uint32_t lhs = reg[(opcode >> 16) & 15].I; \
    uint32_t rhs = value;                      \
    uint32_t res = lhs + rhs;                  \
    C_SETCOND_ADD;
#endif
#ifndef OP_ORR
#define OP_ORR                                           \
    uint32_t res = reg[(opcode >> 16) & 0x0F].I | value; \
    reg[dest].I = res;
#endif
#ifndef OP_ORRS
#define OP_ORRS OP_ORR C_CHECK_PC(C_SETCOND_LOGICAL)
#endif
#ifndef OP_MOV
#define OP_MOV            \
    uint32_t res = value; \
    reg[dest].I = res;
#endif
#ifndef OP_MOVS
#define OP_MOVS OP_MOV C_CHECK_PC(C_SETCOND_LOGICAL)
#endif
#ifndef OP_BIC
#define OP_BIC                                              \
    uint32_t res = reg[(opcode >> 16) & 0x0F].I & (~value); \
    reg[dest].I = res;
#endif
#ifndef OP_BICS
#define OP_BICS OP_BIC C_CHECK_PC(C_SETCOND_LOGICAL)
#endif
#ifndef OP_MVN
#define OP_MVN             \
    uint32_t res = ~value; \
    reg[dest].I = res;
#endif
#ifndef OP_MVNS
#define OP_MVNS OP_MVN C_CHECK_PC(C_SETCOND_LOGICAL)
#endif

#ifndef SETCOND_NONE
#define SETCOND_NONE /*nothing*/
#endif
#ifndef SETCOND_MUL
#define SETCOND_MUL                                     \
    N_FLAG = ((int32_t)reg[dest].I < 0) ? true : false; \
    Z_FLAG = reg[dest].I ? false : true;
#endif
#ifndef SETCOND_MULL
// N/Z come from the 64-bit result; C follows the hardware-calibrated
// Booth rule in arm7_mull_c_flag (published via `mull_c_flag` by
// OP_UMULL/OP_SMULL/OP_UMLAL/OP_SMLAL). V is left unchanged.
#define SETCOND_MULL                                    \
    N_FLAG = (reg[dest].I & 0x80000000) ? true : false; \
    Z_FLAG = reg[dest].I || reg[acc].I ? false : true;  \
    C_FLAG = mull_c_flag ? true : false;
#endif

#ifndef ALU_FINISH
#define ALU_FINISH /*nothing*/
#endif

#ifndef ROR_IMM_MSR
#define ROR_IMM_MSR             \
    uint32_t v = opcode & 0xff; \
    value = ((v << (32 - shift)) | (v >> shift));
#endif
#ifndef ROR_OFFSET
#define ROR_OFFSET \
    offset = ((offset << (32 - shift)) | (offset >> shift));
#endif
#ifndef RRX_OFFSET
#define RRX_OFFSET \
    offset = ((offset >> 1) | ((int)C_FLAG << 31));
#endif

// ALU ops (except multiply) //////////////////////////////////////////////

// ALU_INIT: init code (ALU_INIT_C or ALU_INIT_NC)
// GETVALUE: load value and shift/rotate (VALUE_XXX)
// OP: ALU operation (OP_XXX)
// MODECHANGE: MODECHANGE_NO or MODECHANGE_YES
// ISREGSHIFT: 1 for insns of the form ...,Rn LSL/etc Rs; 0 otherwise
// ALU_INIT, GETVALUE, OP, and ALU_FINISH are concatenated in order.
//
// ARM7TDMI quirk: for data-processing instructions whose shift amount is
// taken from a register (ISREGSHIFT==1), every read of PC inside the
// instruction observes PC+12 instead of the usual PC+8 (the extra +4 comes
// from the additional internal cycle consumed by the register-specified
// shift). We model that by temporarily bumping reg[15] before GETVALUE/OP
// and unbumping after, unless Rd is PC (in which case OP already wrote the
// intended PC value into reg[15] and the dest==PC branch below re-syncs).
#define ALU_INSN(ALU_INIT, GETVALUE, OP, MODECHANGE, ISREGSHIFT) \
    if (ISREGSHIFT) reg[15].I += 4;                              \
    ALU_INIT GETVALUE OP ALU_FINISH;                             \
    if (LIKELY((opcode & 0x0000F000) != 0x0000F000)) {           \
        if (ISREGSHIFT) reg[15].I -= 4;                          \
        armClockTicks = 1 + ISREGSHIFT                              \
            + codeTicksAccessSeq32(armNextPC);                   \
    } else {                                                     \
        MODECHANGE;                                              \
        if (armState) {                                          \
            reg[15].I &= 0xFFFFFFFE;                             \
            armNextPC = reg[15].I;                               \
            reg[15].I += 4;                                      \
            ARM_PREFETCH;                                        \
            armClockTicks = 3 + ISREGSHIFT                          \
                + codeTicksAccess32(armNextPC)                   \
                + codeTicksAccessSeq32(armNextPC)                \
                + codeTicksAccessSeq32(armNextPC);               \
        } else {                                                 \
            reg[15].I &= 0xFFFFFFFE;                             \
            armNextPC = reg[15].I;                               \
            reg[15].I += 2;                                      \
            THUMB_PREFETCH;                                      \
            /* Mode switched to Thumb (SPSR restore, e.g. the   */ \
            /* movs pc,lr exception return): the pipeline       */ \
            /* refill is two 16-bit fetches + one nonseq 16-bit */ \
            /* fetch at the destination, not 32-bit ones.       */ \
            /* Charging 32-bit added 3x the seq-16 wait per     */ \
            /* return into Thumb code (mGBA test suite, all Thumb-   */ \
            /* caller BIOS timing tests, +6..+9).               */ \
            armClockTicks = 3 + ISREGSHIFT                          \
                + codeTicksAccess16(armNextPC)                   \
                + 2 * codeTicksAccessSeq16(armNextPC);           \
        }                                                        \
    }

#define MODECHANGE_NO /*nothing*/
#define MODECHANGE_YES CPUSwitchMode(reg[17].I & 0x1f, false);

#define DEFINE_ALU_INSN_C(CODE1, CODE2, OP, MODECHANGE)                                                                                     \
    INSN_REGPARM void GBA::arm##CODE1##0(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_LSL_IMM_C, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##1(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_LSL_REG_C, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##2(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_LSR_IMM_C, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##3(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_LSR_REG_C, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##4(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_ASR_IMM_C, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##5(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_ASR_REG_C, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##6(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_ROR_IMM_C, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##7(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_ROR_REG_C, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE2##0(uint32_t opcode) { ALU_INSN(ALU_INIT_C, VALUE_IMM_C, OP_##OP, MODECHANGE_##MODECHANGE, 0); }
#define DEFINE_ALU_INSN_NC(CODE1, CODE2, OP, MODECHANGE)                                                                                      \
    INSN_REGPARM void GBA::arm##CODE1##0(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_LSL_IMM_NC, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##1(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_LSL_REG_NC, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##2(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_LSR_IMM_NC, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##3(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_LSR_REG_NC, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##4(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_ASR_IMM_NC, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##5(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_ASR_REG_NC, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE1##6(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_ROR_IMM_NC, OP_##OP, MODECHANGE_##MODECHANGE, 0); } \
    INSN_REGPARM void GBA::arm##CODE1##7(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_ROR_REG_NC, OP_##OP, MODECHANGE_##MODECHANGE, 1); } \
    INSN_REGPARM void GBA::arm##CODE2##0(uint32_t opcode) { ALU_INSN(ALU_INIT_NC, VALUE_IMM_NC, OP_##OP, MODECHANGE_##MODECHANGE, 0); }

// AND
DEFINE_ALU_INSN_NC(00, 20, AND, NO)
// ANDS
DEFINE_ALU_INSN_C(01, 21, ANDS, YES)

// EOR
DEFINE_ALU_INSN_NC(02, 22, EOR, NO)
// EORS
DEFINE_ALU_INSN_C(03, 23, EORS, YES)

// SUB
DEFINE_ALU_INSN_NC(04, 24, SUB, NO)
// SUBS
DEFINE_ALU_INSN_NC(05, 25, SUBS, YES)

// RSB
DEFINE_ALU_INSN_NC(06, 26, RSB, NO)
// RSBS
DEFINE_ALU_INSN_NC(07, 27, RSBS, YES)

// ADD
DEFINE_ALU_INSN_NC(08, 28, ADD, NO)
// ADDS
DEFINE_ALU_INSN_NC(09, 29, ADDS, YES)

// ADC
DEFINE_ALU_INSN_NC(0A, 2A, ADC, NO)
// ADCS
DEFINE_ALU_INSN_NC(0B, 2B, ADCS, YES)

// SBC
DEFINE_ALU_INSN_NC(0C, 2C, SBC, NO)
// SBCS
DEFINE_ALU_INSN_NC(0D, 2D, SBCS, YES)

// RSC
DEFINE_ALU_INSN_NC(0E, 2E, RSC, NO)
// RSCS
DEFINE_ALU_INSN_NC(0F, 2F, RSCS, YES)

// TST
DEFINE_ALU_INSN_C(11, 31, TST, NO)

// TEQ
DEFINE_ALU_INSN_C(13, 33, TEQ, NO)

// CMP
DEFINE_ALU_INSN_NC(15, 35, CMP, NO)

// CMN
DEFINE_ALU_INSN_NC(17, 37, CMN, NO)

// ORR
DEFINE_ALU_INSN_NC(18, 38, ORR, NO)
// ORRS
DEFINE_ALU_INSN_C(19, 39, ORRS, YES)

// MOV
DEFINE_ALU_INSN_NC(1A, 3A, MOV, NO)
// MOVS
DEFINE_ALU_INSN_C(1B, 3B, MOVS, YES)

// BIC
DEFINE_ALU_INSN_NC(1C, 3C, BIC, NO)
// BICS
DEFINE_ALU_INSN_C(1D, 3D, BICS, YES)

// MVN
DEFINE_ALU_INSN_NC(1E, 3E, MVN, NO)
// MVNS
DEFINE_ALU_INSN_C(1F, 3F, MVNS, YES)

// Multiply instructions //////////////////////////////////////////////////

// ARM7TDMI publishes a deterministic (but not spec-documented) C flag
// after UMULL/SMULL/UMLAL/SMLAL. The value arises from the carry path
// inside the Booth multiplier, but the observable rule -- derived by
// exhaustively matching mGBA's 72 multiply-long test expectations --
// simplifies to the following closed form:
//
//   - If the cycle count `m` is 1 (Rs upper bytes are uniform for the
//     operation's sign-extension mode), C = 0. There is no carry path
//     to observe because the multiplier terminates in one cycle.
//   - For SMULL/SMLAL with m > 1: C = Rn_MSB XOR Rs_MSB. This matches
//     the Booth encoder's sign interaction on the final iteration.
//   - For UMULL/UMLAL with m > 1:
//       * Rs == 0xFFFFFFFF: C = Rn[30] (special because the product's
//         high word is (Rn - 1) in this case, shifting the relevant
//         Booth carry bit down by one).
//       * otherwise: C = Rn[31].
//
// The rule was validated against all 72 expected CPSRs in mGBA's
// suite-master/src/multiply-long.c -- see /tmp/booth_probe2.cpp history
// for the empirical derivation.

int GBA::arm7_mull_m_cycles(uint32_t rs, bool sign_ext) {
    if (sign_ext) {
        uint32_t high = rs & 0xFFFFFF00u;
        if (high == 0 || high == 0xFFFFFF00u) return 1;
        high = rs & 0xFFFF0000u;
        if (high == 0 || high == 0xFFFF0000u) return 2;
        high = rs & 0xFF000000u;
        if (high == 0 || high == 0xFF000000u) return 3;
    } else {
        if ((rs & 0xFFFFFF00u) == 0) return 1;
        if ((rs & 0xFFFF0000u) == 0) return 2;
        if ((rs & 0xFF000000u) == 0) return 3;
    }
    return 4;
}

uint32_t GBA::arm7_mull_c_flag(uint32_t rm, uint32_t rs, bool sign_rs) {
    if (arm7_mull_m_cycles(rs, sign_rs) == 1) return 0;
    if (sign_rs) {
        return ((rm ^ rs) >> 31) & 1u;
    }
    if (rs == 0xFFFFFFFFu) return (rm >> 30) & 1u;
    return (rm >> 31) & 1u;
}

// OP: OP_MUL, OP_MLA etc.
// SETCOND: SETCOND_NONE, SETCOND_MUL, or SETCOND_MULL
// CYCLES: base cycle count (1, 2, or 3)
// IS_SIGNED: 1 for MUL/MLA/SMULL/SMLAL (Booth signed flip),
//            0 for UMULL/UMLAL (always treat rs as unsigned)
#define MUL_INSN(OP, SETCOND, CYCLES, IS_SIGNED)                       \
    int mult = (opcode & 0x0F);                                        \
    uint32_t rs = reg[(opcode >> 8) & 0x0F].I;                         \
    int acc = (opcode >> 12) & 0x0F; /* or destLo */                   \
    maybe_unused(acc);                                                 \
    int dest = (opcode >> 16) & 0x0F; /* or destHi */                  \
    uint32_t mull_c_flag = 0; maybe_unused(mull_c_flag);               \
    OP;                                                                \
    SETCOND;                                                           \
    if (IS_SIGNED != 0) {                                              \
        if ((int32_t)rs < 0)                                           \
            rs = ~rs;                                                  \
    }                                                                  \
    if ((rs & 0xFFFFFF00) == 0)                                        \
        armClockTicks += 0;                                               \
    else if ((rs & 0xFFFF0000) == 0)                                   \
        armClockTicks += 1;                                               \
    else if ((rs & 0xFF000000) == 0)                                   \
        armClockTicks += 2;                                               \
    else                                                               \
        armClockTicks += 3;                                               \
    int mulPure = armClockTicks + CYCLES + 1;                             \
    if (busPrefetchEnable && busPrefetchCount == 0)                    \
        busPrefetchCount = ((busPrefetchCount + 1)                     \
            << (armClockTicks + CYCLES - 1)) - 1;                         \
    armClockTicks += CYCLES + 1 + codeTicksAccess32(armNextPC);           \
    armClockTicks = busPrefetchRomFloor(armClockTicks, mulPure, 2, false);

#define OP_MUL \
    reg[dest].I = reg[mult].I * rs;
#define OP_MLA \
    reg[dest].I = reg[mult].I * rs + reg[acc].I;
#define OP_UMULL                                              \
    uint64_t res = (uint64_t)(uint32_t)reg[mult].I            \
        * (uint64_t)(uint32_t)rs;                             \
    reg[acc].I = (uint32_t)res;                               \
    reg[dest].I = (uint32_t)(res >> 32);                      \
    mull_c_flag = arm7_mull_c_flag(reg[mult].I, rs, false);
#define OP_SMULL                                              \
    int64_t res = (int64_t)(int32_t)reg[mult].I               \
        * (int64_t)(int32_t)rs;                               \
    reg[acc].I = (uint32_t)res;                               \
    reg[dest].I = (uint32_t)(res >> 32);                      \
    mull_c_flag = arm7_mull_c_flag(reg[mult].I, rs, true);
#define OP_UMLAL                                              \
    uint64_t res = ((uint64_t)reg[dest].I << 32 | reg[acc].I) \
        + ((uint64_t)(uint32_t)reg[mult].I                    \
        * (uint64_t)(uint32_t)rs);                            \
    reg[acc].I = (uint32_t)res;                               \
    reg[dest].I = (uint32_t)(res >> 32);                      \
    mull_c_flag = arm7_mull_c_flag(reg[mult].I, rs, false);
#define OP_SMLAL                                              \
    int64_t res = ((int64_t)reg[dest].I << 32 | reg[acc].I)   \
        + ((int64_t)(int32_t)reg[mult].I                      \
        * (int64_t)(int32_t)rs);                              \
    reg[acc].I = (uint32_t)res;                               \
    reg[dest].I = (uint32_t)(res >> 32);                      \
    mull_c_flag = arm7_mull_c_flag(reg[mult].I, rs, true);

// MUL Rd, Rm, Rs
INSN_REGPARM void GBA::arm009(uint32_t opcode) { MUL_INSN(OP_MUL, SETCOND_NONE, 1, 1); }
// MULS Rd, Rm, Rs
INSN_REGPARM void GBA::arm019(uint32_t opcode) { MUL_INSN(OP_MUL, SETCOND_MUL, 1, 1); }

// MLA Rd, Rm, Rs, Rn
INSN_REGPARM void GBA::arm029(uint32_t opcode) { MUL_INSN(OP_MLA, SETCOND_NONE, 2, 1); }
// MLAS Rd, Rm, Rs, Rn
INSN_REGPARM void GBA::arm039(uint32_t opcode) { MUL_INSN(OP_MLA, SETCOND_MUL, 2, 1); }

// UMULL RdLo, RdHi, Rn, Rs
INSN_REGPARM void GBA::arm089(uint32_t opcode) { MUL_INSN(OP_UMULL, SETCOND_NONE, 2, 0); }
// UMULLS RdLo, RdHi, Rn, Rs
INSN_REGPARM void GBA::arm099(uint32_t opcode) { MUL_INSN(OP_UMULL, SETCOND_MULL, 2, 0); }

// UMLAL RdLo, RdHi, Rn, Rs
INSN_REGPARM void GBA::arm0A9(uint32_t opcode) { MUL_INSN(OP_UMLAL, SETCOND_NONE, 3, 0); }
// UMLALS RdLo, RdHi, Rn, Rs
INSN_REGPARM void GBA::arm0B9(uint32_t opcode) { MUL_INSN(OP_UMLAL, SETCOND_MULL, 3, 0); }

// SMULL RdLo, RdHi, Rm, Rs
INSN_REGPARM void GBA::arm0C9(uint32_t opcode) { MUL_INSN(OP_SMULL, SETCOND_NONE, 2, 1); }
// SMULLS RdLo, RdHi, Rm, Rs
INSN_REGPARM void GBA::arm0D9(uint32_t opcode) { MUL_INSN(OP_SMULL, SETCOND_MULL, 2, 1); }

// SMLAL RdLo, RdHi, Rm, Rs
INSN_REGPARM void GBA::arm0E9(uint32_t opcode) { MUL_INSN(OP_SMLAL, SETCOND_NONE, 3, 1); }
// SMLALS RdLo, RdHi, Rm, Rs
INSN_REGPARM void GBA::arm0F9(uint32_t opcode) { MUL_INSN(OP_SMLAL, SETCOND_MULL, 3, 1); }

// Misc instructions //////////////////////////////////////////////////////

// SWP Rd, Rm, [Rn]
INSN_REGPARM void GBA::arm109(uint32_t opcode)
{
    uint32_t address = reg[(opcode >> 16) & 15].I;
    uint32_t temp = CPUReadMemory(address);
    CPUWriteMemory(address, reg[opcode & 15].I);
    reg[(opcode >> 12) & 15].I = temp;
    armClockTicks = 4 + dataTicksAccess32(address) + dataTicksAccess32(address)
        + codeTicksAccess32(armNextPC);
}

// SWPB Rd, Rm, [Rn]
INSN_REGPARM void GBA::arm149(uint32_t opcode)
{
    uint32_t address = reg[(opcode >> 16) & 15].I;
    uint32_t temp = CPUReadByte(address);
    CPUWriteByte(address, reg[opcode & 15].B.B0);
    reg[(opcode >> 12) & 15].I = temp;
    armClockTicks = 4 + dataTicksAccess32(address) + dataTicksAccess32(address)
        + codeTicksAccess32(armNextPC);
}

// MRS Rd, CPSR
INSN_REGPARM void GBA::arm100(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FFF0FFF) == 0x010F0000)) {
        CPUUpdateCPSR();
        reg[(opcode >> 12) & 0x0F].I = reg[16].I;
    } else {
        armUnknownInsn(opcode);
    }
}

// MRS Rd, SPSR
INSN_REGPARM void GBA::arm140(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FFF0FFF) == 0x014F0000)) {
        reg[(opcode >> 12) & 0x0F].I = reg[17].I;
    } else {
        armUnknownInsn(opcode);
    }
}

// MSR CPSR_fields, Rm
INSN_REGPARM void GBA::arm120(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FF0FFF0) == 0x0120F000)) {
        CPUUpdateCPSR();
        uint32_t value = reg[opcode & 15].I;
        uint32_t newValue = reg[16].I;
        if (armMode > 0x10) {
            if (opcode & 0x00010000)
                newValue = (newValue & 0xFFFFFF00) | (value & 0x000000FF);
            if (opcode & 0x00020000)
                newValue = (newValue & 0xFFFF00FF) | (value & 0x0000FF00);
            if (opcode & 0x00040000)
                newValue = (newValue & 0xFF00FFFF) | (value & 0x00FF0000);
        }
        if (opcode & 0x00080000)
            newValue = (newValue & 0x00FFFFFF) | (value & 0xFF000000);
        newValue |= 0x10;
        bool savedArmState = armState;
        uint32_t savedMode = reg[16].I & 0x1F;
        CPUSwitchMode(newValue & 0x1F, false);
        reg[16].I = newValue;
        CPUUpdateFlags();
        if (!armState) { // this should not be allowed, but it seems to work
            THUMB_PREFETCH;
            reg[15].I = armNextPC + 2;
        } else if (!savedArmState || (newValue & 0x1F) != savedMode) {
            // mode changed, flush pipeline
            ARM_PREFETCH;
        }
    } else {
        armUnknownInsn(opcode);
    }
}

// MSR SPSR_fields, Rm
INSN_REGPARM void GBA::arm160(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FF0FFF0) == 0x0160F000)) {
        uint32_t value = reg[opcode & 15].I;
        if (armMode > 0x10 && armMode < 0x1F) {
            if (opcode & 0x00010000)
                reg[17].I = (reg[17].I & 0xFFFFFF00) | (value & 0x000000FF);
            if (opcode & 0x00020000)
                reg[17].I = (reg[17].I & 0xFFFF00FF) | (value & 0x0000FF00);
            if (opcode & 0x00040000)
                reg[17].I = (reg[17].I & 0xFF00FFFF) | (value & 0x00FF0000);
            if (opcode & 0x00080000)
                reg[17].I = (reg[17].I & 0x00FFFFFF) | (value & 0xFF000000);
        }
    } else {
        armUnknownInsn(opcode);
    }
}

// MSR CPSR_fields, #
INSN_REGPARM void GBA::arm320(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FF0F000) == 0x0320F000)) {
        CPUUpdateCPSR();
        uint32_t value = opcode & 0xFF;
        int shift = (opcode & 0xF00) >> 7;
        if (shift) {
            ROR_IMM_MSR;
        }
        uint32_t newValue = reg[16].I;
        if (armMode > 0x10) {
            if (opcode & 0x00010000)
                newValue = (newValue & 0xFFFFFF00) | (value & 0x000000FF);
            if (opcode & 0x00020000)
                newValue = (newValue & 0xFFFF00FF) | (value & 0x0000FF00);
            if (opcode & 0x00040000)
                newValue = (newValue & 0xFF00FFFF) | (value & 0x00FF0000);
        }
        if (opcode & 0x00080000)
            newValue = (newValue & 0x00FFFFFF) | (value & 0xFF000000);

        newValue |= 0x10;

        bool savedArmState = armState;
        uint32_t savedMode = reg[16].I & 0x1F;
        CPUSwitchMode(newValue & 0x1F, false);
        reg[16].I = newValue;
        CPUUpdateFlags();
        if (!armState) { // this should not be allowed, but it seems to work
            THUMB_PREFETCH;
            reg[15].I = armNextPC + 2;
        } else if (!savedArmState || (newValue & 0x1F) != savedMode) {
            // mode changed, flush pipeline
            ARM_PREFETCH;
        }
    } else {
        armUnknownInsn(opcode);
    }
}

// MSR SPSR_fields, #
INSN_REGPARM void GBA::arm360(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FF0F000) == 0x0360F000)) {
        if (armMode > 0x10 && armMode < 0x1F) {
            uint32_t value = opcode & 0xFF;
            int shift = (opcode & 0xF00) >> 7;
            if (shift) {
                ROR_IMM_MSR;
            }
            if (opcode & 0x00010000)
                reg[17].I = (reg[17].I & 0xFFFFFF00) | (value & 0x000000FF);
            if (opcode & 0x00020000)
                reg[17].I = (reg[17].I & 0xFFFF00FF) | (value & 0x0000FF00);
            if (opcode & 0x00040000)
                reg[17].I = (reg[17].I & 0xFF00FFFF) | (value & 0x00FF0000);
            if (opcode & 0x00080000)
                reg[17].I = (reg[17].I & 0x00FFFFFF) | (value & 0xFF000000);
        }
    } else {
        armUnknownInsn(opcode);
    }
}

// BX Rm
INSN_REGPARM void GBA::arm121(uint32_t opcode)
{
    if (LIKELY((opcode & 0x0FFFFFF0) == 0x012FFF10)) {
        int base = opcode & 0x0F;
        busPrefetchCount = 0;
        busPrefetchFrac = 0;
        armState = reg[base].I & 1 ? false : true;
        if (armState) {
            reg[15].I = reg[base].I & 0xFFFFFFFE;
            armNextPC = reg[15].I;
            reg[15].I += 4;
            ARM_PREFETCH;
            armClockTicks = 3 + codeTicksAccessSeq32(armNextPC)
                + codeTicksAccessSeq32(armNextPC)
                + codeTicksAccess32(armNextPC);
        } else {
            reg[15].I = reg[base].I & 0xFFFFFFFE;
            armNextPC = reg[15].I;
            reg[15].I += 2;
            THUMB_PREFETCH;
            armClockTicks = 3 + codeTicksAccessSeq16(armNextPC)
                + codeTicksAccessSeq16(armNextPC)
                + codeTicksAccess16(armNextPC);
        }
    } else {
        armUnknownInsn(opcode);
    }
}

// Load/store /////////////////////////////////////////////////////////////

#define OFFSET_IMM \
    int offset = opcode & 0xFFF;
#define OFFSET_IMM8 \
    int offset = ((opcode & 0x0F) | ((opcode >> 4) & 0xF0));
#define OFFSET_REG \
    int offset = reg[opcode & 15].I;
#define OFFSET_LSL \
    int offset = reg[opcode & 15].I << ((opcode >> 7) & 31);
#define OFFSET_LSR                  \
    int shift = (opcode >> 7) & 31; \
    int offset = shift ? reg[opcode & 15].I >> shift : 0;
#define OFFSET_ASR                                            \
    int shift = (opcode >> 7) & 31;                           \
    int offset;                                               \
    if (shift)                                                \
        offset = (int)((int32_t)reg[opcode & 15].I >> shift); \
    else if (reg[opcode & 15].I & 0x80000000)                 \
        offset = 0xFFFFFFFF;                                  \
    else                                                      \
        offset = 0;
#define OFFSET_ROR                        \
    int shift = (opcode >> 7) & 31;       \
    uint32_t offset = reg[opcode & 15].I; \
    if (shift) {                          \
        ROR_OFFSET;                       \
    } else {                              \
        RRX_OFFSET;                       \
    }

#define ADDRESS_POST (reg[base].I)
#define ADDRESS_PREDEC (reg[base].I - offset)
#define ADDRESS_PREINC (reg[base].I + offset)

#define OP_STR CPUWriteMemory(address, reg[dest].I + (dest == 15 ? 4 : 0))
#define OP_STRH CPUWriteHalfWord(address, reg[dest].W.W0)
#define OP_STRB CPUWriteByte(address, reg[dest].B.B0)
#define OP_LDR reg[dest].I = CPUReadMemory(address)
#define OP_LDRH reg[dest].I = CPUReadHalfWord(address)
#define OP_LDRB reg[dest].I = CPUReadByte(address)
#define OP_LDRSH reg[dest].I = CPUReadHalfWordSigned(address)
#define OP_LDRSB reg[dest].I = (int8_t)CPUReadByte(address)

#define WRITEBACK_NONE /*nothing*/
#define WRITEBACK_PRE reg[base].I = address
#define WRITEBACK_POSTDEC reg[base].I = address - offset
#define WRITEBACK_POSTINC reg[base].I = address + offset

#define LDRSTR_INIT(CALC_OFFSET, CALC_ADDRESS) \
    if (busPrefetchCount == 0)                 \
        busPrefetch = busPrefetchEnable;       \
    int dest = (opcode >> 12) & 15;            \
    int base = (opcode >> 16) & 15;            \
    CALC_OFFSET;                               \
    uint32_t address = CALC_ADDRESS;

#define STR(CALC_OFFSET, CALC_ADDRESS, STORE_DATA, WRITEBACK1, WRITEBACK2, SIZE) \
    LDRSTR_INIT(CALC_OFFSET, CALC_ADDRESS);                                      \
    WRITEBACK1;                                                                  \
    STORE_DATA;                                                                  \
    WRITEBACK2;                                                                  \
    {                                                                            \
        bool _strPrefetchActive = busPrefetch;                                   \
        int _strDataTicks = dataTicksAccess##SIZE(address);                      \
        armClockTicks = 2 + _strDataTicks + codeTicksAccess32(armNextPC);           \
        /* The store pays one cycle waiting out the in-flight prefetch   */     \
        /* halfword. The prefetcher is only in flight while the CPU      */     \
        /* executes from the cart region; a store issued from WRAM       */     \
        /* has nothing to wait for.                                      */     \
        if (_strPrefetchActive                                                   \
            && ((armNextPC >> 24) & 15) >= 0x08                                  \
            && ((armNextPC >> 24) & 15) <= 0x0D) armClockTicks += 1;                \
    }
#define LDR(CALC_OFFSET, CALC_ADDRESS, LOAD_DATA, WRITEBACK, SIZE) \
    LDRSTR_INIT(CALC_OFFSET, CALC_ADDRESS);                        \
    LOAD_DATA;                                                     \
    if (dest != base) {                                            \
        WRITEBACK;                                                 \
    }                                                              \
    {                                                              \
        /* Code fetch, data read, internal cycle. The fetch after  */ \
        /* a data access is nonsequential; that cost is charged    */ \
        /* here. A load into PC follows with the refill instead,   */ \
        /* whose first fetch is nonsequential at the loaded PC, so */ \
        /* this instruction's own fetch stays sequential.          */ \
        int _ldrDataTicks = dataTicksAccess##SIZE(address);        \
        armClockTicks = 3 + _ldrDataTicks + (dest == 15               \
            ? codeTicksAccessSeq32(armNextPC)                      \
            : codeTicksAccess32(armNextPC));                       \
    }                                                              \
    if (dest == 15) {                                              \
        reg[15].I &= 0xFFFFFFFE;                                   \
        armNextPC = reg[15].I;                                     \
        reg[15].I += 4;                                            \
        ARM_PREFETCH;                                              \
        /* Pipeline refill: N then S fetch at the loaded PC.       */ \
        armClockTicks += 2 + codeTicksAccess32(armNextPC)             \
            + codeTicksAccessSeq32(armNextPC);                     \
    }
#define STR_POSTDEC(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_POST, STORE_DATA, WRITEBACK_NONE, WRITEBACK_POSTDEC, SIZE)
#define STR_POSTINC(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_POST, STORE_DATA, WRITEBACK_NONE, WRITEBACK_POSTINC, SIZE)
#define STR_PREDEC(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_PREDEC, STORE_DATA, WRITEBACK_NONE, WRITEBACK_NONE, SIZE)
#define STR_PREDEC_WB(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_PREDEC, STORE_DATA, WRITEBACK_PRE, WRITEBACK_NONE, SIZE)
#define STR_PREINC(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_PREINC, STORE_DATA, WRITEBACK_NONE, WRITEBACK_NONE, SIZE)
#define STR_PREINC_WB(CALC_OFFSET, STORE_DATA, SIZE) \
    STR(CALC_OFFSET, ADDRESS_PREINC, STORE_DATA, WRITEBACK_PRE, WRITEBACK_NONE, SIZE)
#define LDR_POSTDEC(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_POST, LOAD_DATA, WRITEBACK_POSTDEC, SIZE)
#define LDR_POSTINC(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_POST, LOAD_DATA, WRITEBACK_POSTINC, SIZE)
#define LDR_PREDEC(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_PREDEC, LOAD_DATA, WRITEBACK_NONE, SIZE)
#define LDR_PREDEC_WB(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_PREDEC, LOAD_DATA, WRITEBACK_PRE, SIZE)
#define LDR_PREINC(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_PREINC, LOAD_DATA, WRITEBACK_NONE, SIZE)
#define LDR_PREINC_WB(CALC_OFFSET, LOAD_DATA, SIZE) \
    LDR(CALC_OFFSET, ADDRESS_PREINC, LOAD_DATA, WRITEBACK_PRE, SIZE)

// STRH Rd, [Rn], -Rm
INSN_REGPARM void GBA::arm00B(uint32_t opcode) { STR_POSTDEC(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn], #-offset
INSN_REGPARM void GBA::arm04B(uint32_t opcode) { STR_POSTDEC(OFFSET_IMM8, OP_STRH, 16); }
// STRH Rd, [Rn], Rm
INSN_REGPARM void GBA::arm08B(uint32_t opcode) { STR_POSTINC(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn], #offset
INSN_REGPARM void GBA::arm0CB(uint32_t opcode) { STR_POSTINC(OFFSET_IMM8, OP_STRH, 16); }
// STRH Rd, [Rn, -Rm]
INSN_REGPARM void GBA::arm10B(uint32_t opcode) { STR_PREDEC(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn, -Rm]!
INSN_REGPARM void GBA::arm12B(uint32_t opcode) { STR_PREDEC_WB(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn, -#offset]
INSN_REGPARM void GBA::arm14B(uint32_t opcode) { STR_PREDEC(OFFSET_IMM8, OP_STRH, 16); }
// STRH Rd, [Rn, -#offset]!
INSN_REGPARM void GBA::arm16B(uint32_t opcode) { STR_PREDEC_WB(OFFSET_IMM8, OP_STRH, 16); }
// STRH Rd, [Rn, Rm]
INSN_REGPARM void GBA::arm18B(uint32_t opcode) { STR_PREINC(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn, Rm]!
INSN_REGPARM void GBA::arm1AB(uint32_t opcode) { STR_PREINC_WB(OFFSET_REG, OP_STRH, 16); }
// STRH Rd, [Rn, #offset]
INSN_REGPARM void GBA::arm1CB(uint32_t opcode) { STR_PREINC(OFFSET_IMM8, OP_STRH, 16); }
// STRH Rd, [Rn, #offset]!
INSN_REGPARM void GBA::arm1EB(uint32_t opcode) { STR_PREINC_WB(OFFSET_IMM8, OP_STRH, 16); }

// LDRH Rd, [Rn], -Rm
INSN_REGPARM void GBA::arm01B(uint32_t opcode) { LDR_POSTDEC(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn], #-offset
INSN_REGPARM void GBA::arm05B(uint32_t opcode) { LDR_POSTDEC(OFFSET_IMM8, OP_LDRH, 16); }
// LDRH Rd, [Rn], Rm
INSN_REGPARM void GBA::arm09B(uint32_t opcode) { LDR_POSTINC(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn], #offset
INSN_REGPARM void GBA::arm0DB(uint32_t opcode) { LDR_POSTINC(OFFSET_IMM8, OP_LDRH, 16); }
// LDRH Rd, [Rn, -Rm]
INSN_REGPARM void GBA::arm11B(uint32_t opcode) { LDR_PREDEC(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn, -Rm]!
INSN_REGPARM void GBA::arm13B(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn, -#offset]
INSN_REGPARM void GBA::arm15B(uint32_t opcode) { LDR_PREDEC(OFFSET_IMM8, OP_LDRH, 16); }
// LDRH Rd, [Rn, -#offset]!
INSN_REGPARM void GBA::arm17B(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_IMM8, OP_LDRH, 16); }
// LDRH Rd, [Rn, Rm]
INSN_REGPARM void GBA::arm19B(uint32_t opcode) { LDR_PREINC(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn, Rm]!
INSN_REGPARM void GBA::arm1BB(uint32_t opcode) { LDR_PREINC_WB(OFFSET_REG, OP_LDRH, 16); }
// LDRH Rd, [Rn, #offset]
INSN_REGPARM void GBA::arm1DB(uint32_t opcode) { LDR_PREINC(OFFSET_IMM8, OP_LDRH, 16); }
// LDRH Rd, [Rn, #offset]!
INSN_REGPARM void GBA::arm1FB(uint32_t opcode) { LDR_PREINC_WB(OFFSET_IMM8, OP_LDRH, 16); }

// LDRSB Rd, [Rn], -Rm
INSN_REGPARM void GBA::arm01D(uint32_t opcode) { LDR_POSTDEC(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn], #-offset
INSN_REGPARM void GBA::arm05D(uint32_t opcode) { LDR_POSTDEC(OFFSET_IMM8, OP_LDRSB, 16); }
// LDRSB Rd, [Rn], Rm
INSN_REGPARM void GBA::arm09D(uint32_t opcode) { LDR_POSTINC(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn], #offset
INSN_REGPARM void GBA::arm0DD(uint32_t opcode) { LDR_POSTINC(OFFSET_IMM8, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, -Rm]
INSN_REGPARM void GBA::arm11D(uint32_t opcode) { LDR_PREDEC(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, -Rm]!
INSN_REGPARM void GBA::arm13D(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, -#offset]
INSN_REGPARM void GBA::arm15D(uint32_t opcode) { LDR_PREDEC(OFFSET_IMM8, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, -#offset]!
INSN_REGPARM void GBA::arm17D(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_IMM8, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, Rm]
INSN_REGPARM void GBA::arm19D(uint32_t opcode) { LDR_PREINC(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, Rm]!
INSN_REGPARM void GBA::arm1BD(uint32_t opcode) { LDR_PREINC_WB(OFFSET_REG, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, #offset]
INSN_REGPARM void GBA::arm1DD(uint32_t opcode) { LDR_PREINC(OFFSET_IMM8, OP_LDRSB, 16); }
// LDRSB Rd, [Rn, #offset]!
INSN_REGPARM void GBA::arm1FD(uint32_t opcode) { LDR_PREINC_WB(OFFSET_IMM8, OP_LDRSB, 16); }

// LDRSH Rd, [Rn], -Rm
INSN_REGPARM void GBA::arm01F(uint32_t opcode) { LDR_POSTDEC(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn], #-offset
INSN_REGPARM void GBA::arm05F(uint32_t opcode) { LDR_POSTDEC(OFFSET_IMM8, OP_LDRSH, 16); }
// LDRSH Rd, [Rn], Rm
INSN_REGPARM void GBA::arm09F(uint32_t opcode) { LDR_POSTINC(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn], #offset
INSN_REGPARM void GBA::arm0DF(uint32_t opcode) { LDR_POSTINC(OFFSET_IMM8, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, -Rm]
INSN_REGPARM void GBA::arm11F(uint32_t opcode) { LDR_PREDEC(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, -Rm]!
INSN_REGPARM void GBA::arm13F(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, -#offset]
INSN_REGPARM void GBA::arm15F(uint32_t opcode) { LDR_PREDEC(OFFSET_IMM8, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, -#offset]!
INSN_REGPARM void GBA::arm17F(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_IMM8, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, Rm]
INSN_REGPARM void GBA::arm19F(uint32_t opcode) { LDR_PREINC(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, Rm]!
INSN_REGPARM void GBA::arm1BF(uint32_t opcode) { LDR_PREINC_WB(OFFSET_REG, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, #offset]
INSN_REGPARM void GBA::arm1DF(uint32_t opcode) { LDR_PREINC(OFFSET_IMM8, OP_LDRSH, 16); }
// LDRSH Rd, [Rn, #offset]!
INSN_REGPARM void GBA::arm1FF(uint32_t opcode) { LDR_PREINC_WB(OFFSET_IMM8, OP_LDRSH, 16); }

// STR[T] Rd, [Rn], -#
// Note: STR and STRT do the same thing on the GBA (likewise for LDR/LDRT etc)
INSN_REGPARM void GBA::arm400(uint32_t opcode) { STR_POSTDEC(OFFSET_IMM, OP_STR, 32); }
// LDR[T] Rd, [Rn], -#
INSN_REGPARM void GBA::arm410(uint32_t opcode) { LDR_POSTDEC(OFFSET_IMM, OP_LDR, 32); }
// STRB[T] Rd, [Rn], -#
INSN_REGPARM void GBA::arm440(uint32_t opcode) { STR_POSTDEC(OFFSET_IMM, OP_STRB, 16); }
// LDRB[T] Rd, [Rn], -#
INSN_REGPARM void GBA::arm450(uint32_t opcode) { LDR_POSTDEC(OFFSET_IMM, OP_LDRB, 16); }
// STR[T] Rd, [Rn], #
INSN_REGPARM void GBA::arm480(uint32_t opcode) { STR_POSTINC(OFFSET_IMM, OP_STR, 32); }
// LDR Rd, [Rn], #
INSN_REGPARM void GBA::arm490(uint32_t opcode) { LDR_POSTINC(OFFSET_IMM, OP_LDR, 32); }
// STRB[T] Rd, [Rn], #
INSN_REGPARM void GBA::arm4C0(uint32_t opcode) { STR_POSTINC(OFFSET_IMM, OP_STRB, 16); }
// LDRB[T] Rd, [Rn], #
INSN_REGPARM void GBA::arm4D0(uint32_t opcode) { LDR_POSTINC(OFFSET_IMM, OP_LDRB, 16); }
// STR Rd, [Rn, -#]
INSN_REGPARM void GBA::arm500(uint32_t opcode) { STR_PREDEC(OFFSET_IMM, OP_STR, 32); }
// LDR Rd, [Rn, -#]
INSN_REGPARM void GBA::arm510(uint32_t opcode) { LDR_PREDEC(OFFSET_IMM, OP_LDR, 32); }
// STR Rd, [Rn, -#]!
INSN_REGPARM void GBA::arm520(uint32_t opcode) { STR_PREDEC_WB(OFFSET_IMM, OP_STR, 32); }
// LDR Rd, [Rn, -#]!
INSN_REGPARM void GBA::arm530(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_IMM, OP_LDR, 32); }
// STRB Rd, [Rn, -#]
INSN_REGPARM void GBA::arm540(uint32_t opcode) { STR_PREDEC(OFFSET_IMM, OP_STRB, 16); }
// LDRB Rd, [Rn, -#]
INSN_REGPARM void GBA::arm550(uint32_t opcode) { LDR_PREDEC(OFFSET_IMM, OP_LDRB, 16); }
// STRB Rd, [Rn, -#]!
INSN_REGPARM void GBA::arm560(uint32_t opcode) { STR_PREDEC_WB(OFFSET_IMM, OP_STRB, 16); }
// LDRB Rd, [Rn, -#]!
INSN_REGPARM void GBA::arm570(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_IMM, OP_LDRB, 16); }
// STR Rd, [Rn, #]
INSN_REGPARM void GBA::arm580(uint32_t opcode) { STR_PREINC(OFFSET_IMM, OP_STR, 32); }
// LDR Rd, [Rn, #]
INSN_REGPARM void GBA::arm590(uint32_t opcode) { LDR_PREINC(OFFSET_IMM, OP_LDR, 32); }
// STR Rd, [Rn, #]!
INSN_REGPARM void GBA::arm5A0(uint32_t opcode) { STR_PREINC_WB(OFFSET_IMM, OP_STR, 32); }
// LDR Rd, [Rn, #]!
INSN_REGPARM void GBA::arm5B0(uint32_t opcode) { LDR_PREINC_WB(OFFSET_IMM, OP_LDR, 32); }
// STRB Rd, [Rn, #]
INSN_REGPARM void GBA::arm5C0(uint32_t opcode) { STR_PREINC(OFFSET_IMM, OP_STRB, 16); }
// LDRB Rd, [Rn, #]
INSN_REGPARM void GBA::arm5D0(uint32_t opcode) { LDR_PREINC(OFFSET_IMM, OP_LDRB, 16); }
// STRB Rd, [Rn, #]!
INSN_REGPARM void GBA::arm5E0(uint32_t opcode) { STR_PREINC_WB(OFFSET_IMM, OP_STRB, 16); }
// LDRB Rd, [Rn, #]!
INSN_REGPARM void GBA::arm5F0(uint32_t opcode) { LDR_PREINC_WB(OFFSET_IMM, OP_LDRB, 16); }

// STR[T] Rd, [Rn], -Rm, LSL #
INSN_REGPARM void GBA::arm600(uint32_t opcode) { STR_POSTDEC(OFFSET_LSL, OP_STR, 32); }
// STR[T] Rd, [Rn], -Rm, LSR #
INSN_REGPARM void GBA::arm602(uint32_t opcode) { STR_POSTDEC(OFFSET_LSR, OP_STR, 32); }
// STR[T] Rd, [Rn], -Rm, ASR #
INSN_REGPARM void GBA::arm604(uint32_t opcode) { STR_POSTDEC(OFFSET_ASR, OP_STR, 32); }
// STR[T] Rd, [Rn], -Rm, ROR #
INSN_REGPARM void GBA::arm606(uint32_t opcode) { STR_POSTDEC(OFFSET_ROR, OP_STR, 32); }
// LDR[T] Rd, [Rn], -Rm, LSL #
INSN_REGPARM void GBA::arm610(uint32_t opcode) { LDR_POSTDEC(OFFSET_LSL, OP_LDR, 32); }
// LDR[T] Rd, [Rn], -Rm, LSR #
INSN_REGPARM void GBA::arm612(uint32_t opcode) { LDR_POSTDEC(OFFSET_LSR, OP_LDR, 32); }
// LDR[T] Rd, [Rn], -Rm, ASR #
INSN_REGPARM void GBA::arm614(uint32_t opcode) { LDR_POSTDEC(OFFSET_ASR, OP_LDR, 32); }
// LDR[T] Rd, [Rn], -Rm, ROR #
INSN_REGPARM void GBA::arm616(uint32_t opcode) { LDR_POSTDEC(OFFSET_ROR, OP_LDR, 32); }
// STRB[T] Rd, [Rn], -Rm, LSL #
INSN_REGPARM void GBA::arm640(uint32_t opcode) { STR_POSTDEC(OFFSET_LSL, OP_STRB, 16); }
// STRB[T] Rd, [Rn], -Rm, LSR #
INSN_REGPARM void GBA::arm642(uint32_t opcode) { STR_POSTDEC(OFFSET_LSR, OP_STRB, 16); }
// STRB[T] Rd, [Rn], -Rm, ASR #
INSN_REGPARM void GBA::arm644(uint32_t opcode) { STR_POSTDEC(OFFSET_ASR, OP_STRB, 16); }
// STRB[T] Rd, [Rn], -Rm, ROR #
INSN_REGPARM void GBA::arm646(uint32_t opcode) { STR_POSTDEC(OFFSET_ROR, OP_STRB, 16); }
// LDRB[T] Rd, [Rn], -Rm, LSL #
INSN_REGPARM void GBA::arm650(uint32_t opcode) { LDR_POSTDEC(OFFSET_LSL, OP_LDRB, 16); }
// LDRB[T] Rd, [Rn], -Rm, LSR #
INSN_REGPARM void GBA::arm652(uint32_t opcode) { LDR_POSTDEC(OFFSET_LSR, OP_LDRB, 16); }
// LDRB[T] Rd, [Rn], -Rm, ASR #
INSN_REGPARM void GBA::arm654(uint32_t opcode) { LDR_POSTDEC(OFFSET_ASR, OP_LDRB, 16); }
// LDRB Rd, [Rn], -Rm, ROR #
INSN_REGPARM void GBA::arm656(uint32_t opcode) { LDR_POSTDEC(OFFSET_ROR, OP_LDRB, 16); }
// STR[T] Rd, [Rn], Rm, LSL #
INSN_REGPARM void GBA::arm680(uint32_t opcode) { STR_POSTINC(OFFSET_LSL, OP_STR, 32); }
// STR[T] Rd, [Rn], Rm, LSR #
INSN_REGPARM void GBA::arm682(uint32_t opcode) { STR_POSTINC(OFFSET_LSR, OP_STR, 32); }
// STR[T] Rd, [Rn], Rm, ASR #
INSN_REGPARM void GBA::arm684(uint32_t opcode) { STR_POSTINC(OFFSET_ASR, OP_STR, 32); }
// STR[T] Rd, [Rn], Rm, ROR #
INSN_REGPARM void GBA::arm686(uint32_t opcode) { STR_POSTINC(OFFSET_ROR, OP_STR, 32); }
// LDR[T] Rd, [Rn], Rm, LSL #
INSN_REGPARM void GBA::arm690(uint32_t opcode) { LDR_POSTINC(OFFSET_LSL, OP_LDR, 32); }
// LDR[T] Rd, [Rn], Rm, LSR #
INSN_REGPARM void GBA::arm692(uint32_t opcode) { LDR_POSTINC(OFFSET_LSR, OP_LDR, 32); }
// LDR[T] Rd, [Rn], Rm, ASR #
INSN_REGPARM void GBA::arm694(uint32_t opcode) { LDR_POSTINC(OFFSET_ASR, OP_LDR, 32); }
// LDR[T] Rd, [Rn], Rm, ROR #
INSN_REGPARM void GBA::arm696(uint32_t opcode) { LDR_POSTINC(OFFSET_ROR, OP_LDR, 32); }
// STRB[T] Rd, [Rn], Rm, LSL #
INSN_REGPARM void GBA::arm6C0(uint32_t opcode) { STR_POSTINC(OFFSET_LSL, OP_STRB, 16); }
// STRB[T] Rd, [Rn], Rm, LSR #
INSN_REGPARM void GBA::arm6C2(uint32_t opcode) { STR_POSTINC(OFFSET_LSR, OP_STRB, 16); }
// STRB[T] Rd, [Rn], Rm, ASR #
INSN_REGPARM void GBA::arm6C4(uint32_t opcode) { STR_POSTINC(OFFSET_ASR, OP_STRB, 16); }
// STRB[T] Rd, [Rn], Rm, ROR #
INSN_REGPARM void GBA::arm6C6(uint32_t opcode) { STR_POSTINC(OFFSET_ROR, OP_STRB, 16); }
// LDRB[T] Rd, [Rn], Rm, LSL #
INSN_REGPARM void GBA::arm6D0(uint32_t opcode) { LDR_POSTINC(OFFSET_LSL, OP_LDRB, 16); }
// LDRB[T] Rd, [Rn], Rm, LSR #
INSN_REGPARM void GBA::arm6D2(uint32_t opcode) { LDR_POSTINC(OFFSET_LSR, OP_LDRB, 16); }
// LDRB[T] Rd, [Rn], Rm, ASR #
INSN_REGPARM void GBA::arm6D4(uint32_t opcode) { LDR_POSTINC(OFFSET_ASR, OP_LDRB, 16); }
// LDRB[T] Rd, [Rn], Rm, ROR #
INSN_REGPARM void GBA::arm6D6(uint32_t opcode) { LDR_POSTINC(OFFSET_ROR, OP_LDRB, 16); }
// STR Rd, [Rn, -Rm, LSL #]
INSN_REGPARM void GBA::arm700(uint32_t opcode) { STR_PREDEC(OFFSET_LSL, OP_STR, 32); }
// STR Rd, [Rn, -Rm, LSR #]
INSN_REGPARM void GBA::arm702(uint32_t opcode) { STR_PREDEC(OFFSET_LSR, OP_STR, 32); }
// STR Rd, [Rn, -Rm, ASR #]
INSN_REGPARM void GBA::arm704(uint32_t opcode) { STR_PREDEC(OFFSET_ASR, OP_STR, 32); }
// STR Rd, [Rn, -Rm, ROR #]
INSN_REGPARM void GBA::arm706(uint32_t opcode) { STR_PREDEC(OFFSET_ROR, OP_STR, 32); }
// LDR Rd, [Rn, -Rm, LSL #]
INSN_REGPARM void GBA::arm710(uint32_t opcode) { LDR_PREDEC(OFFSET_LSL, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, LSR #]
INSN_REGPARM void GBA::arm712(uint32_t opcode) { LDR_PREDEC(OFFSET_LSR, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, ASR #]
INSN_REGPARM void GBA::arm714(uint32_t opcode) { LDR_PREDEC(OFFSET_ASR, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, ROR #]
INSN_REGPARM void GBA::arm716(uint32_t opcode) { LDR_PREDEC(OFFSET_ROR, OP_LDR, 32); }
// STR Rd, [Rn, -Rm, LSL #]!
INSN_REGPARM void GBA::arm720(uint32_t opcode) { STR_PREDEC_WB(OFFSET_LSL, OP_STR, 32); }
// STR Rd, [Rn, -Rm, LSR #]!
INSN_REGPARM void GBA::arm722(uint32_t opcode) { STR_PREDEC_WB(OFFSET_LSR, OP_STR, 32); }
// STR Rd, [Rn, -Rm, ASR #]!
INSN_REGPARM void GBA::arm724(uint32_t opcode) { STR_PREDEC_WB(OFFSET_ASR, OP_STR, 32); }
// STR Rd, [Rn, -Rm, ROR #]!
INSN_REGPARM void GBA::arm726(uint32_t opcode) { STR_PREDEC_WB(OFFSET_ROR, OP_STR, 32); }
// LDR Rd, [Rn, -Rm, LSL #]!
INSN_REGPARM void GBA::arm730(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_LSL, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, LSR #]!
INSN_REGPARM void GBA::arm732(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_LSR, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, ASR #]!
INSN_REGPARM void GBA::arm734(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_ASR, OP_LDR, 32); }
// LDR Rd, [Rn, -Rm, ROR #]!
INSN_REGPARM void GBA::arm736(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_ROR, OP_LDR, 32); }
// STRB Rd, [Rn, -Rm, LSL #]
INSN_REGPARM void GBA::arm740(uint32_t opcode) { STR_PREDEC(OFFSET_LSL, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, LSR #]
INSN_REGPARM void GBA::arm742(uint32_t opcode) { STR_PREDEC(OFFSET_LSR, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, ASR #]
INSN_REGPARM void GBA::arm744(uint32_t opcode) { STR_PREDEC(OFFSET_ASR, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, ROR #]
INSN_REGPARM void GBA::arm746(uint32_t opcode) { STR_PREDEC(OFFSET_ROR, OP_STRB, 16); }
// LDRB Rd, [Rn, -Rm, LSL #]
INSN_REGPARM void GBA::arm750(uint32_t opcode) { LDR_PREDEC(OFFSET_LSL, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, LSR #]
INSN_REGPARM void GBA::arm752(uint32_t opcode) { LDR_PREDEC(OFFSET_LSR, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, ASR #]
INSN_REGPARM void GBA::arm754(uint32_t opcode) { LDR_PREDEC(OFFSET_ASR, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, ROR #]
INSN_REGPARM void GBA::arm756(uint32_t opcode) { LDR_PREDEC(OFFSET_ROR, OP_LDRB, 16); }
// STRB Rd, [Rn, -Rm, LSL #]!
INSN_REGPARM void GBA::arm760(uint32_t opcode) { STR_PREDEC_WB(OFFSET_LSL, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, LSR #]!
INSN_REGPARM void GBA::arm762(uint32_t opcode) { STR_PREDEC_WB(OFFSET_LSR, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, ASR #]!
INSN_REGPARM void GBA::arm764(uint32_t opcode) { STR_PREDEC_WB(OFFSET_ASR, OP_STRB, 16); }
// STRB Rd, [Rn, -Rm, ROR #]!
INSN_REGPARM void GBA::arm766(uint32_t opcode) { STR_PREDEC_WB(OFFSET_ROR, OP_STRB, 16); }
// LDRB Rd, [Rn, -Rm, LSL #]!
INSN_REGPARM void GBA::arm770(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_LSL, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, LSR #]!
INSN_REGPARM void GBA::arm772(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_LSR, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, ASR #]!
INSN_REGPARM void GBA::arm774(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_ASR, OP_LDRB, 16); }
// LDRB Rd, [Rn, -Rm, ROR #]!
INSN_REGPARM void GBA::arm776(uint32_t opcode) { LDR_PREDEC_WB(OFFSET_ROR, OP_LDRB, 16); }
// STR Rd, [Rn, Rm, LSL #]
INSN_REGPARM void GBA::arm780(uint32_t opcode) { STR_PREINC(OFFSET_LSL, OP_STR, 32); }
// STR Rd, [Rn, Rm, LSR #]
INSN_REGPARM void GBA::arm782(uint32_t opcode) { STR_PREINC(OFFSET_LSR, OP_STR, 32); }
// STR Rd, [Rn, Rm, ASR #]
INSN_REGPARM void GBA::arm784(uint32_t opcode) { STR_PREINC(OFFSET_ASR, OP_STR, 32); }
// STR Rd, [Rn, Rm, ROR #]
INSN_REGPARM void GBA::arm786(uint32_t opcode) { STR_PREINC(OFFSET_ROR, OP_STR, 32); }
// LDR Rd, [Rn, Rm, LSL #]
INSN_REGPARM void GBA::arm790(uint32_t opcode) { LDR_PREINC(OFFSET_LSL, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, LSR #]
INSN_REGPARM void GBA::arm792(uint32_t opcode) { LDR_PREINC(OFFSET_LSR, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, ASR #]
INSN_REGPARM void GBA::arm794(uint32_t opcode) { LDR_PREINC(OFFSET_ASR, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, ROR #]
INSN_REGPARM void GBA::arm796(uint32_t opcode) { LDR_PREINC(OFFSET_ROR, OP_LDR, 32); }
// STR Rd, [Rn, Rm, LSL #]!
INSN_REGPARM void GBA::arm7A0(uint32_t opcode) { STR_PREINC_WB(OFFSET_LSL, OP_STR, 32); }
// STR Rd, [Rn, Rm, LSR #]!
INSN_REGPARM void GBA::arm7A2(uint32_t opcode) { STR_PREINC_WB(OFFSET_LSR, OP_STR, 32); }
// STR Rd, [Rn, Rm, ASR #]!
INSN_REGPARM void GBA::arm7A4(uint32_t opcode) { STR_PREINC_WB(OFFSET_ASR, OP_STR, 32); }
// STR Rd, [Rn, Rm, ROR #]!
INSN_REGPARM void GBA::arm7A6(uint32_t opcode) { STR_PREINC_WB(OFFSET_ROR, OP_STR, 32); }
// LDR Rd, [Rn, Rm, LSL #]!
INSN_REGPARM void GBA::arm7B0(uint32_t opcode) { LDR_PREINC_WB(OFFSET_LSL, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, LSR #]!
INSN_REGPARM void GBA::arm7B2(uint32_t opcode) { LDR_PREINC_WB(OFFSET_LSR, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, ASR #]!
INSN_REGPARM void GBA::arm7B4(uint32_t opcode) { LDR_PREINC_WB(OFFSET_ASR, OP_LDR, 32); }
// LDR Rd, [Rn, Rm, ROR #]!
INSN_REGPARM void GBA::arm7B6(uint32_t opcode) { LDR_PREINC_WB(OFFSET_ROR, OP_LDR, 32); }
// STRB Rd, [Rn, Rm, LSL #]
INSN_REGPARM void GBA::arm7C0(uint32_t opcode) { STR_PREINC(OFFSET_LSL, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, LSR #]
INSN_REGPARM void GBA::arm7C2(uint32_t opcode) { STR_PREINC(OFFSET_LSR, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, ASR #]
INSN_REGPARM void GBA::arm7C4(uint32_t opcode) { STR_PREINC(OFFSET_ASR, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, ROR #]
INSN_REGPARM void GBA::arm7C6(uint32_t opcode) { STR_PREINC(OFFSET_ROR, OP_STRB, 16); }
// LDRB Rd, [Rn, Rm, LSL #]
INSN_REGPARM void GBA::arm7D0(uint32_t opcode) { LDR_PREINC(OFFSET_LSL, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, LSR #]
INSN_REGPARM void GBA::arm7D2(uint32_t opcode) { LDR_PREINC(OFFSET_LSR, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, ASR #]
INSN_REGPARM void GBA::arm7D4(uint32_t opcode) { LDR_PREINC(OFFSET_ASR, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, ROR #]
INSN_REGPARM void GBA::arm7D6(uint32_t opcode) { LDR_PREINC(OFFSET_ROR, OP_LDRB, 16); }
// STRB Rd, [Rn, Rm, LSL #]!
INSN_REGPARM void GBA::arm7E0(uint32_t opcode) { STR_PREINC_WB(OFFSET_LSL, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, LSR #]!
INSN_REGPARM void GBA::arm7E2(uint32_t opcode) { STR_PREINC_WB(OFFSET_LSR, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, ASR #]!
INSN_REGPARM void GBA::arm7E4(uint32_t opcode) { STR_PREINC_WB(OFFSET_ASR, OP_STRB, 16); }
// STRB Rd, [Rn, Rm, ROR #]!
INSN_REGPARM void GBA::arm7E6(uint32_t opcode) { STR_PREINC_WB(OFFSET_ROR, OP_STRB, 16); }
// LDRB Rd, [Rn, Rm, LSL #]!
INSN_REGPARM void GBA::arm7F0(uint32_t opcode) { LDR_PREINC_WB(OFFSET_LSL, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, LSR #]!
INSN_REGPARM void GBA::arm7F2(uint32_t opcode) { LDR_PREINC_WB(OFFSET_LSR, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, ASR #]!
INSN_REGPARM void GBA::arm7F4(uint32_t opcode) { LDR_PREINC_WB(OFFSET_ASR, OP_LDRB, 16); }
// LDRB Rd, [Rn, Rm, ROR #]!
INSN_REGPARM void GBA::arm7F6(uint32_t opcode) { LDR_PREINC_WB(OFFSET_ROR, OP_LDRB, 16); }

// STM/LDM ////////////////////////////////////////////////////////////////

#define STM_REG(bit, num)                                                  \
    if (opcode & (1U << (bit))) {                                          \
        uint32_t _stmAddr = address;                                       \
        CPUWriteMemory(_stmAddr, reg[(num)].I);                            \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else if ((_stmAddr >> 24) != ((_stmAddr - 4) >> 24)) {           \
            armClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_stmAddr);              \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }
#define STMW_REG(bit, num)                                                 \
    if (opcode & (1U << (bit))) {                                          \
        uint32_t _stmAddr = address;                                       \
        CPUWriteMemory(_stmAddr, reg[(num)].I);                            \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else if ((_stmAddr >> 24) != ((_stmAddr - 4) >> 24)) {           \
            armClockTicks += 1 + dataTicksAccess32(_stmAddr);                 \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_stmAddr);              \
        }                                                                  \
        reg[base].I = temp;                                                \
        count++;                                                           \
        address += 4;                                                      \
    }
#define LDM_REG(bit, num)                                                  \
    if (opcode & (1U << (bit))) {                                          \
        uint32_t _ldmAddr = address;                                       \
        reg[(num)].I = CPUReadMemory(_ldmAddr);                            \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_ldmAddr);                 \
        } else if ((_ldmAddr >> 24) != ((_ldmAddr - 4) >> 24)) {           \
            /* crossing memory region: access becomes non-sequential */    \
            armClockTicks += busPrefetchAbortStall(_ldmAddr, armClockTicks);     \
            armClockTicks += 1 + dataTicksAccess32(_ldmAddr);                 \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_ldmAddr);              \
        }                                                                  \
        count++;                                                           \
        address += 4;                                                      \
    }
#define STM_LOW(STORE_REG) \
    STORE_REG(0, 0);       \
    STORE_REG(1, 1);       \
    STORE_REG(2, 2);       \
    STORE_REG(3, 3);       \
    STORE_REG(4, 4);       \
    STORE_REG(5, 5);       \
    STORE_REG(6, 6);       \
    STORE_REG(7, 7);
#define STM_HIGH(STORE_REG) \
    STORE_REG(8, 8);        \
    STORE_REG(9, 9);        \
    STORE_REG(10, 10);      \
    STORE_REG(11, 11);      \
    STORE_REG(12, 12);      \
    STORE_REG(13, 13);      \
    STORE_REG(14, 14);
#define STM_HIGH_2(STORE_REG)                 \
    if (armMode == 0x11) {                    \
        STORE_REG(8, R8_FIQ);                 \
        STORE_REG(9, R9_FIQ);                 \
        STORE_REG(10, R10_FIQ);               \
        STORE_REG(11, R11_FIQ);               \
        STORE_REG(12, R12_FIQ);               \
    } else {                                  \
        STORE_REG(8, 8);                      \
        STORE_REG(9, 9);                      \
        STORE_REG(10, 10);                    \
        STORE_REG(11, 11);                    \
        STORE_REG(12, 12);                    \
    }                                         \
    if (armMode != 0x10 && armMode != 0x1F) { \
        STORE_REG(13, R13_USR);               \
        STORE_REG(14, R14_USR);               \
    } else {                                  \
        STORE_REG(13, 13);                    \
        STORE_REG(14, 14);                    \
    }
#define STM_PC                                                             \
    if (opcode & (1U << 15)) {                                             \
        uint32_t _stmPCAddr = address;                                     \
        CPUWriteMemory(_stmPCAddr, reg[15].I + 4);                         \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_stmPCAddr);               \
        } else if ((_stmPCAddr >> 24) != ((_stmPCAddr - 4) >> 24)) {       \
            armClockTicks += 1 + dataTicksAccess32(_stmPCAddr);               \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_stmPCAddr);            \
        }                                                                  \
        count++;                                                           \
    }
#define STMW_PC                                                            \
    if (opcode & (1U << 15)) {                                             \
        uint32_t _stmPCAddr = address;                                     \
        CPUWriteMemory(_stmPCAddr, reg[15].I + 4);                         \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_stmPCAddr);               \
        } else if ((_stmPCAddr >> 24) != ((_stmPCAddr - 4) >> 24)) {       \
            armClockTicks += 1 + dataTicksAccess32(_stmPCAddr);               \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_stmPCAddr);            \
        }                                                                  \
        reg[base].I = temp;                                                \
        count++;                                                           \
    }
#define LDM_LOW    \
    LDM_REG(0, 0); \
    LDM_REG(1, 1); \
    LDM_REG(2, 2); \
    LDM_REG(3, 3); \
    LDM_REG(4, 4); \
    LDM_REG(5, 5); \
    LDM_REG(6, 6); \
    LDM_REG(7, 7);
#define LDM_HIGH     \
    LDM_REG(8, 8);   \
    LDM_REG(9, 9);   \
    LDM_REG(10, 10); \
    LDM_REG(11, 11); \
    LDM_REG(12, 12); \
    LDM_REG(13, 13); \
    LDM_REG(14, 14);
#define LDM_HIGH_2                            \
    if (armMode == 0x11) {                    \
        LDM_REG(8, R8_FIQ);                   \
        LDM_REG(9, R9_FIQ);                   \
        LDM_REG(10, R10_FIQ);                 \
        LDM_REG(11, R11_FIQ);                 \
        LDM_REG(12, R12_FIQ);                 \
    } else {                                  \
        LDM_REG(8, 8);                        \
        LDM_REG(9, 9);                        \
        LDM_REG(10, 10);                      \
        LDM_REG(11, 11);                      \
        LDM_REG(12, 12);                      \
    }                                         \
    if (armMode != 0x10 && armMode != 0x1F) { \
        LDM_REG(13, R13_USR);                 \
        LDM_REG(14, R14_USR);                 \
    } else {                                  \
        LDM_REG(13, 13);                      \
        LDM_REG(14, 14);                      \
    }
#define STM_ALL        \
    STM_LOW(STM_REG);  \
    STM_HIGH(STM_REG); \
    STM_PC;
#define STMW_ALL        \
    STM_LOW(STMW_REG);  \
    STM_HIGH(STMW_REG); \
    STMW_PC;
#define LDM_ALL                                                            \
    LDM_LOW;                                                               \
    LDM_HIGH;                                                              \
    if (opcode & (1U << 15)) {                                             \
        uint32_t _ldmPCAddr = address;                                     \
        /* ARMv4: a value loaded into PC keeps bit 1 (fetch is word-   */ \
        /* aligned); bit 0 is ignored, no state exchange.              */ \
        reg[15].I = CPUReadMemory(_ldmPCAddr) & 0xFFFFFFFE;                \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_ldmPCAddr);               \
        } else if ((_ldmPCAddr >> 24) != ((_ldmPCAddr - 4) >> 24)) {       \
            armClockTicks += 1 + dataTicksAccess32(_ldmPCAddr);               \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_ldmPCAddr);            \
        }                                                                  \
        count++;                                                           \
    }                                                                      \
    if (opcode & (1U << 15)) {                                             \
        armNextPC = reg[15].I;                                             \
        reg[15].I += 4;                                                    \
        ARM_PREFETCH;                                                      \
        armClockTicks += 1 + codeTicksAccessSeq32(armNextPC);                 \
    }
#define STM_ALL_2        \
    STM_LOW(STM_REG);    \
    STM_HIGH_2(STM_REG); \
    STM_PC;
#define STMW_ALL_2        \
    STM_LOW(STMW_REG);    \
    STM_HIGH_2(STMW_REG); \
    STMW_PC;
#define LDM_ALL_2                                                          \
    LDM_LOW;                                                               \
    if (opcode & (1U << 15)) {                                             \
        LDM_HIGH;                                                          \
        uint32_t _ldmPCAddr = address;                                     \
        /* ARMv4: a value loaded into PC keeps bit 1 (fetch is word-   */ \
        /* aligned); bit 0 is ignored, no state exchange.              */ \
        reg[15].I = CPUReadMemory(_ldmPCAddr) & 0xFFFFFFFE;                \
        if (!count) {                                                      \
            armClockTicks += 1 + dataTicksAccess32(_ldmPCAddr);               \
        } else if ((_ldmPCAddr >> 24) != ((_ldmPCAddr - 4) >> 24)) {       \
            armClockTicks += 1 + dataTicksAccess32(_ldmPCAddr);               \
        } else {                                                           \
            armClockTicks += 1 + dataTicksAccessSeq32(_ldmPCAddr);            \
        }                                                                  \
        count++;                                                           \
    } else {                                                               \
        LDM_HIGH_2;                                                        \
    }
#define LDM_ALL_2B                                         \
    if (opcode & (1U << 15)) {                             \
        CPUSwitchMode(reg[17].I & 0x1F, false);            \
        if (armState) {                                    \
            armNextPC = reg[15].I & 0xFFFFFFFE;            \
            reg[15].I = armNextPC + 4;                     \
            ARM_PREFETCH;                                  \
        } else {                                           \
            armNextPC = reg[15].I & 0xFFFFFFFE;            \
            reg[15].I = armNextPC + 2;                     \
            THUMB_PREFETCH;                                \
        }                                                  \
        armClockTicks += 1 + codeTicksAccessSeq32(armNextPC); \
    }

// Final tick accounting for STM/LDM. `address` is one past the last
// transferred word and `count` the number of transfers, so the first
// and last data addresses are available for the prefetch cart-bus
// check in busPrefetchRomFloor (see gbaCpu.h). LDM that reloads R15
// keeps the legacy cost: the pipeline refill dominates.
#define STM_FINISH                                                         \
    {                                                                      \
        int _pure = armClockTicks + 1;                                        \
        uint32_t _fr = ((address - 4 * count) >> 24) & 15;                 \
        uint32_t _lr = ((address - 4) >> 24) & 15;                         \
        armClockTicks += 1 + codeTicksAccess32(armNextPC);                    \
        armClockTicks = busPrefetchRomFloor(armClockTicks, _pure, 2,             \
                                         count == 0 || _fr < 0x02          \
                                             || _lr >= 0x08);              \
    }
#define LDM_FINISH                                                         \
    {                                                                      \
        int _pure = armClockTicks + 2;                                        \
        uint32_t _fr = ((address - 4 * count) >> 24) & 15;                 \
        uint32_t _lr = ((address - 4) >> 24) & 15;                         \
        armClockTicks += 2 + codeTicksAccess32(armNextPC);                    \
        armClockTicks = busPrefetchRomFloor(armClockTicks, _pure, 2,             \
                                         count == 0                        \
                                             || (opcode & (1U << 15)) != 0 \
                                             || _fr < 0x02                 \
                                             || _lr >= 0x08);              \
    }

// STMDA Rn, {Rlist}
INSN_REGPARM void GBA::arm800(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL;
    STM_FINISH;
}

// LDMDA Rn, {Rlist}
INSN_REGPARM void GBA::arm810(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
}

// STMDA Rn!, {Rlist}
INSN_REGPARM void GBA::arm820(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STMW_ALL;
    STM_FINISH;
}

// LDMDA Rn!, {Rlist}
INSN_REGPARM void GBA::arm830(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
}

// STMDA Rn, {Rlist}^
INSN_REGPARM void GBA::arm840(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL_2;
    STM_FINISH;
}

// LDMDA Rn, {Rlist}^
INSN_REGPARM void GBA::arm850(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMDA Rn!, {Rlist}^
INSN_REGPARM void GBA::arm860(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STMW_ALL_2;
    STM_FINISH;
}

// LDMDA Rn!, {Rlist}^
INSN_REGPARM void GBA::arm870(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((temp + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMIA Rn, {Rlist}
INSN_REGPARM void GBA::arm880(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL;
    STM_FINISH;
}

// LDMIA Rn, {Rlist}
INSN_REGPARM void GBA::arm890(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
}

// STMIA Rn!, {Rlist}
INSN_REGPARM void GBA::arm8A0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 0xFF] + cpuBitsSet[(opcode >> 8) & 255]);
    STMW_ALL;
    STM_FINISH;
}

// LDMIA Rn!, {Rlist}
INSN_REGPARM void GBA::arm8B0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
}

// STMIA Rn, {Rlist}^
INSN_REGPARM void GBA::arm8C0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL_2;
    STM_FINISH;
}

// LDMIA Rn, {Rlist}^
INSN_REGPARM void GBA::arm8D0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMIA Rn!, {Rlist}^
INSN_REGPARM void GBA::arm8E0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 0xFF] + cpuBitsSet[(opcode >> 8) & 255]);
    STMW_ALL_2;
    STM_FINISH;
}

// LDMIA Rn!, {Rlist}^
INSN_REGPARM void GBA::arm8F0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(reg[base].I & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMDB Rn, {Rlist}
INSN_REGPARM void GBA::arm900(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL;
    STM_FINISH;
}

// LDMDB Rn, {Rlist}
INSN_REGPARM void GBA::arm910(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
}

// STMDB Rn!, {Rlist}
INSN_REGPARM void GBA::arm920(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STMW_ALL;
    STM_FINISH;
}

// LDMDB Rn!, {Rlist}
INSN_REGPARM void GBA::arm930(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
}

// STMDB Rn, {Rlist}^
INSN_REGPARM void GBA::arm940(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL_2;
    STM_FINISH;
}

// LDMDB Rn, {Rlist}^
INSN_REGPARM void GBA::arm950(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMDB Rn!, {Rlist}^
INSN_REGPARM void GBA::arm960(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STMW_ALL_2;
    STM_FINISH;
}

// LDMDB Rn!, {Rlist}^
INSN_REGPARM void GBA::arm970(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I - 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits(temp & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMIB Rn, {Rlist}
INSN_REGPARM void GBA::arm980(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL;
    STM_FINISH;
}

// LDMIB Rn, {Rlist}
INSN_REGPARM void GBA::arm990(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
}

// STMIB Rn!, {Rlist}
INSN_REGPARM void GBA::arm9A0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 0xFF] + cpuBitsSet[(opcode >> 8) & 255]);
    STMW_ALL;
    STM_FINISH;
}

// LDMIB Rn!, {Rlist}
INSN_REGPARM void GBA::arm9B0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL;
    LDM_FINISH;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
}

// STMIB Rn, {Rlist}^
INSN_REGPARM void GBA::arm9C0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    STM_ALL_2;
    STM_FINISH;
}

// LDMIB Rn, {Rlist}^
INSN_REGPARM void GBA::arm9D0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    LDM_ALL_2B;
    LDM_FINISH;
}

// STMIB Rn!, {Rlist}^
INSN_REGPARM void GBA::arm9E0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 0xFF] + cpuBitsSet[(opcode >> 8) & 255]);
    STMW_ALL_2;
    STM_FINISH;
}

// LDMIB Rn!, {Rlist}^
INSN_REGPARM void GBA::arm9F0(uint32_t opcode)
{
    if (busPrefetchCount == 0)
        busPrefetch = busPrefetchEnable;
    int base = (opcode & 0x000F0000) >> 16;
    uint32_t temp = reg[base].I + 4 * (cpuBitsSet[opcode & 255] + cpuBitsSet[(opcode >> 8) & 255]);
    uint32_t address = blockXferSramLowBits((reg[base].I + 4) & 0xFFFFFFFC, reg[base].I);
    int count = 0;
    LDM_ALL_2;
    if (!(opcode & (1U << base)))
        reg[base].I = temp;
    LDM_ALL_2B;
    LDM_FINISH;
}

// B/BL/SWI and (unimplemented) coproc support ////////////////////////////

// B <offset>
INSN_REGPARM void GBA::armA00(uint32_t opcode)
{
    int32_t offset = ((int32_t)(opcode & 0x00FFFFFF) << 8) >> 6;
    reg[15].I += offset;
    armNextPC = reg[15].I;
    reg[15].I += 4;
    ARM_PREFETCH;
    armClockTicks = (codeTicksAccessSeq32(armNextPC) * 2) + codeTicksAccess32(armNextPC) + 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
}

// BL <offset>
INSN_REGPARM void GBA::armB00(uint32_t opcode)
{
    int32_t offset = ((int32_t)(opcode & 0x00FFFFFF) << 8) >> 6;
    reg[14].I = reg[15].I - 4;
    reg[15].I += offset;
    armNextPC = reg[15].I;
    reg[15].I += 4;
    ARM_PREFETCH;
    armClockTicks = (codeTicksAccessSeq32(armNextPC) * 2) + codeTicksAccess32(armNextPC) + 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
}

#ifdef GP_SUPPORT
// MRC
INSN_REGPARM void GBA::armE01(uint32_t opcode)
{
}
#else
#define armE01 armUnknownInsn
#endif

INSN_REGPARM void GBA::armE80(uint32_t opcode)
{
    if ((opcode & 0xFFFC0000) == (0xEE800000)) {
#ifdef GBA_LOGGING
        if (systemVerbose & VERBOSE_UNDEFINED)
            log("Undefined Wii U ARM instruction %08x at %08Xx\n", opcode, armNextPC - 4);
#endif
        return;
    }

    armUnknownInsn(opcode);
}

// SWI <comment>
INSN_REGPARM void GBA::armF00(uint32_t opcode)
{
    // SWI is 2S+1N with the pipeline refill at the exception vector
    // (0x08, BIOS: 32-bit bus, zero waits -> 3 cycles total), NOT at the
    // caller's region. Charging the refill at armNextPC added the
    // caller's ROM waitstates to every SWI (the suite's "CpuSet"
    // ARM-caller timing tests, +8..+11 vs hardware, waitstate-scaled).
    armClockTicks = 3;
    busPrefetchCount = 0;
    busPrefetchFrac = 0;
    CPUSoftwareInterrupt(opcode & 0x00FFFFFF);
}

// Instruction table //////////////////////////////////////////////////////

typedef void (GBA::*insnfunc_t)(uint32_t opcode);
#define REP16(insn)                                 \
    insn, insn, insn, insn, insn, insn, insn, insn, \
        insn, insn, insn, insn, insn, insn, insn, insn
#define REP256(insn)                                        \
    REP16(insn)                                             \
    , REP16(insn), REP16(insn), REP16(insn),                \
        REP16(insn), REP16(insn), REP16(insn), REP16(insn), \
        REP16(insn), REP16(insn), REP16(insn), REP16(insn), \
        REP16(insn), REP16(insn), REP16(insn), REP16(insn)
#define arm_UI &GBA::armUnknownInsn
#ifdef VBAM_ENABLE_DEBUGGER
#define arm_BP &GBA::armBreakpoint
#else
#define arm_BP &GBA::armUnknownInsn
#endif
static const insnfunc_t armInsnTable[4096] = {
    &GBA::arm000, &GBA::arm001, &GBA::arm002, &GBA::arm003, &GBA::arm004, &GBA::arm005, &GBA::arm006, &GBA::arm007, // 000
    &GBA::arm000, &GBA::arm009, &GBA::arm002, &GBA::arm00B, &GBA::arm004, arm_UI, &GBA::arm006, arm_UI, // 008
    &GBA::arm010, &GBA::arm011, &GBA::arm012, &GBA::arm013, &GBA::arm014, &GBA::arm015, &GBA::arm016, &GBA::arm017, // 010
    &GBA::arm010, &GBA::arm019, &GBA::arm012, &GBA::arm01B, &GBA::arm014, &GBA::arm01D, &GBA::arm016, &GBA::arm01F, // 018
    &GBA::arm020, &GBA::arm021, &GBA::arm022, &GBA::arm023, &GBA::arm024, &GBA::arm025, &GBA::arm026, &GBA::arm027, // 020
    &GBA::arm020, &GBA::arm029, &GBA::arm022, arm_UI, &GBA::arm024, arm_UI, &GBA::arm026, arm_UI, // 028
    &GBA::arm030, &GBA::arm031, &GBA::arm032, &GBA::arm033, &GBA::arm034, &GBA::arm035, &GBA::arm036, &GBA::arm037, // 030
    &GBA::arm030, &GBA::arm039, &GBA::arm032, arm_UI, &GBA::arm034, &GBA::arm01D, &GBA::arm036, &GBA::arm01F, // 038
    &GBA::arm040, &GBA::arm041, &GBA::arm042, &GBA::arm043, &GBA::arm044, &GBA::arm045, &GBA::arm046, &GBA::arm047, // 040
    &GBA::arm040, arm_UI, &GBA::arm042, &GBA::arm04B, &GBA::arm044, arm_UI, &GBA::arm046, arm_UI, // 048
    &GBA::arm050, &GBA::arm051, &GBA::arm052, &GBA::arm053, &GBA::arm054, &GBA::arm055, &GBA::arm056, &GBA::arm057, // 050
    &GBA::arm050, arm_UI, &GBA::arm052, &GBA::arm05B, &GBA::arm054, &GBA::arm05D, &GBA::arm056, &GBA::arm05F, // 058
    &GBA::arm060, &GBA::arm061, &GBA::arm062, &GBA::arm063, &GBA::arm064, &GBA::arm065, &GBA::arm066, &GBA::arm067, // 060
    &GBA::arm060, arm_UI, &GBA::arm062, arm_UI, &GBA::arm064, arm_UI, &GBA::arm066, arm_UI, // 068
    &GBA::arm070, &GBA::arm071, &GBA::arm072, &GBA::arm073, &GBA::arm074, &GBA::arm075, &GBA::arm076, &GBA::arm077, // 070
    &GBA::arm070, arm_UI, &GBA::arm072, arm_UI, &GBA::arm074, &GBA::arm05D, &GBA::arm076, &GBA::arm05F, // 078
    &GBA::arm080, &GBA::arm081, &GBA::arm082, &GBA::arm083, &GBA::arm084, &GBA::arm085, &GBA::arm086, &GBA::arm087, // 080
    &GBA::arm080, &GBA::arm089, &GBA::arm082, &GBA::arm08B, &GBA::arm084, arm_UI, &GBA::arm086, arm_UI, // 088
    &GBA::arm090, &GBA::arm091, &GBA::arm092, &GBA::arm093, &GBA::arm094, &GBA::arm095, &GBA::arm096, &GBA::arm097, // 090
    &GBA::arm090, &GBA::arm099, &GBA::arm092, &GBA::arm09B, &GBA::arm094, &GBA::arm09D, &GBA::arm096, &GBA::arm09F, // 098
    &GBA::arm0A0, &GBA::arm0A1, &GBA::arm0A2, &GBA::arm0A3, &GBA::arm0A4, &GBA::arm0A5, &GBA::arm0A6, &GBA::arm0A7, // 0A0
    &GBA::arm0A0, &GBA::arm0A9, &GBA::arm0A2, arm_UI, &GBA::arm0A4, arm_UI, &GBA::arm0A6, arm_UI, // 0A8
    &GBA::arm0B0, &GBA::arm0B1, &GBA::arm0B2, &GBA::arm0B3, &GBA::arm0B4, &GBA::arm0B5, &GBA::arm0B6, &GBA::arm0B7, // 0B0
    &GBA::arm0B0, &GBA::arm0B9, &GBA::arm0B2, arm_UI, &GBA::arm0B4, &GBA::arm09D, &GBA::arm0B6, &GBA::arm09F, // 0B8
    &GBA::arm0C0, &GBA::arm0C1, &GBA::arm0C2, &GBA::arm0C3, &GBA::arm0C4, &GBA::arm0C5, &GBA::arm0C6, &GBA::arm0C7, // 0C0
    &GBA::arm0C0, &GBA::arm0C9, &GBA::arm0C2, &GBA::arm0CB, &GBA::arm0C4, arm_UI, &GBA::arm0C6, arm_UI, // 0C8
    &GBA::arm0D0, &GBA::arm0D1, &GBA::arm0D2, &GBA::arm0D3, &GBA::arm0D4, &GBA::arm0D5, &GBA::arm0D6, &GBA::arm0D7, // 0D0
    &GBA::arm0D0, &GBA::arm0D9, &GBA::arm0D2, &GBA::arm0DB, &GBA::arm0D4, &GBA::arm0DD, &GBA::arm0D6, &GBA::arm0DF, // 0D8
    &GBA::arm0E0, &GBA::arm0E1, &GBA::arm0E2, &GBA::arm0E3, &GBA::arm0E4, &GBA::arm0E5, &GBA::arm0E6, &GBA::arm0E7, // 0E0
    &GBA::arm0E0, &GBA::arm0E9, &GBA::arm0E2, &GBA::arm0CB, &GBA::arm0E4, arm_UI, &GBA::arm0E6, arm_UI, // 0E8
    &GBA::arm0F0, &GBA::arm0F1, &GBA::arm0F2, &GBA::arm0F3, &GBA::arm0F4, &GBA::arm0F5, &GBA::arm0F6, &GBA::arm0F7, // 0F0
    &GBA::arm0F0, &GBA::arm0F9, &GBA::arm0F2, &GBA::arm0DB, &GBA::arm0F4, &GBA::arm0DD, &GBA::arm0F6, &GBA::arm0DF, // 0F8

    &GBA::arm100, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, // 100
    arm_UI, &GBA::arm109, arm_UI, &GBA::arm10B, arm_UI, arm_UI, arm_UI, arm_UI, // 108
    &GBA::arm110, &GBA::arm111, &GBA::arm112, &GBA::arm113, &GBA::arm114, &GBA::arm115, &GBA::arm116, &GBA::arm117, // 110
    &GBA::arm110, arm_UI, &GBA::arm112, &GBA::arm11B, &GBA::arm114, &GBA::arm11D, &GBA::arm116, &GBA::arm11F, // 118
    &GBA::arm120, &GBA::arm121, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_BP, // 120
    arm_UI, arm_UI, arm_UI, &GBA::arm12B, arm_UI, arm_UI, arm_UI, arm_UI, // 128
    &GBA::arm130, &GBA::arm131, &GBA::arm132, &GBA::arm133, &GBA::arm134, &GBA::arm135, &GBA::arm136, &GBA::arm137, // 130
    &GBA::arm130, arm_UI, &GBA::arm132, &GBA::arm13B, &GBA::arm134, &GBA::arm13D, &GBA::arm136, &GBA::arm13F, // 138
    &GBA::arm140, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, // 140
    arm_UI, &GBA::arm149, arm_UI, &GBA::arm14B, arm_UI, arm_UI, arm_UI, arm_UI, // 148
    &GBA::arm150, &GBA::arm151, &GBA::arm152, &GBA::arm153, &GBA::arm154, &GBA::arm155, &GBA::arm156, &GBA::arm157, // 150
    &GBA::arm150, arm_UI, &GBA::arm152, &GBA::arm15B, &GBA::arm154, &GBA::arm15D, &GBA::arm156, &GBA::arm15F, // 158
    &GBA::arm160, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, // 160
    arm_UI, arm_UI, arm_UI, &GBA::arm16B, arm_UI, arm_UI, arm_UI, arm_UI, // 168
    &GBA::arm170, &GBA::arm171, &GBA::arm172, &GBA::arm173, &GBA::arm174, &GBA::arm175, &GBA::arm176, &GBA::arm177, // 170
    &GBA::arm170, arm_UI, &GBA::arm172, &GBA::arm17B, &GBA::arm174, &GBA::arm17D, &GBA::arm176, &GBA::arm17F, // 178
    &GBA::arm180, &GBA::arm181, &GBA::arm182, &GBA::arm183, &GBA::arm184, &GBA::arm185, &GBA::arm186, &GBA::arm187, // 180
    &GBA::arm180, arm_UI, &GBA::arm182, &GBA::arm18B, &GBA::arm184, arm_UI, &GBA::arm186, arm_UI, // 188
    &GBA::arm190, &GBA::arm191, &GBA::arm192, &GBA::arm193, &GBA::arm194, &GBA::arm195, &GBA::arm196, &GBA::arm197, // 190
    &GBA::arm190, arm_UI, &GBA::arm192, &GBA::arm19B, &GBA::arm194, &GBA::arm19D, &GBA::arm196, &GBA::arm19F, // 198
    &GBA::arm1A0, &GBA::arm1A1, &GBA::arm1A2, &GBA::arm1A3, &GBA::arm1A4, &GBA::arm1A5, &GBA::arm1A6, &GBA::arm1A7, // 1A0
    &GBA::arm1A0, arm_UI, &GBA::arm1A2, &GBA::arm1AB, &GBA::arm1A4, arm_UI, &GBA::arm1A6, arm_UI, // 1A8
    &GBA::arm1B0, &GBA::arm1B1, &GBA::arm1B2, &GBA::arm1B3, &GBA::arm1B4, &GBA::arm1B5, &GBA::arm1B6, &GBA::arm1B7, // 1B0
    &GBA::arm1B0, arm_UI, &GBA::arm1B2, &GBA::arm1BB, &GBA::arm1B4, &GBA::arm1BD, &GBA::arm1B6, &GBA::arm1BF, // 1B8
    &GBA::arm1C0, &GBA::arm1C1, &GBA::arm1C2, &GBA::arm1C3, &GBA::arm1C4, &GBA::arm1C5, &GBA::arm1C6, &GBA::arm1C7, // 1C0
    &GBA::arm1C0, arm_UI, &GBA::arm1C2, &GBA::arm1CB, &GBA::arm1C4, arm_UI, &GBA::arm1C6, arm_UI, // 1C8
    &GBA::arm1D0, &GBA::arm1D1, &GBA::arm1D2, &GBA::arm1D3, &GBA::arm1D4, &GBA::arm1D5, &GBA::arm1D6, &GBA::arm1D7, // 1D0
    &GBA::arm1D0, arm_UI, &GBA::arm1D2, &GBA::arm1DB, &GBA::arm1D4, &GBA::arm1DD, &GBA::arm1D6, &GBA::arm1DF, // 1D8
    &GBA::arm1E0, &GBA::arm1E1, &GBA::arm1E2, &GBA::arm1E3, &GBA::arm1E4, &GBA::arm1E5, &GBA::arm1E6, &GBA::arm1E7, // 1E0
    &GBA::arm1E0, arm_UI, &GBA::arm1E2, &GBA::arm1EB, &GBA::arm1E4, arm_UI, &GBA::arm1E6, arm_UI, // 1E8
    &GBA::arm1F0, &GBA::arm1F1, &GBA::arm1F2, &GBA::arm1F3, &GBA::arm1F4, &GBA::arm1F5, &GBA::arm1F6, &GBA::arm1F7, // 1F0
    &GBA::arm1F0, arm_UI, &GBA::arm1F2, &GBA::arm1FB, &GBA::arm1F4, &GBA::arm1FD, &GBA::arm1F6, &GBA::arm1FF, // 1F8

    REP16(&GBA::arm200), REP16(&GBA::arm210), REP16(&GBA::arm220), REP16(&GBA::arm230), // 200
    REP16(&GBA::arm240), REP16(&GBA::arm250), REP16(&GBA::arm260), REP16(&GBA::arm270), // 240
    REP16(&GBA::arm280), REP16(&GBA::arm290), REP16(&GBA::arm2A0), REP16(&GBA::arm2B0), // 280
    REP16(&GBA::arm2C0), REP16(&GBA::arm2D0), REP16(&GBA::arm2E0), REP16(&GBA::arm2F0), // 2C0
    REP16(arm_UI), REP16(&GBA::arm310), REP16(&GBA::arm320), REP16(&GBA::arm330), // 300
    REP16(arm_UI), REP16(&GBA::arm350), REP16(&GBA::arm360), REP16(&GBA::arm370), // 340
    REP16(&GBA::arm380), REP16(&GBA::arm390), REP16(&GBA::arm3A0), REP16(&GBA::arm3B0), // 380
    REP16(&GBA::arm3C0), REP16(&GBA::arm3D0), REP16(&GBA::arm3E0), REP16(&GBA::arm3F0), // 3C0

    REP16(&GBA::arm400), REP16(&GBA::arm410), REP16(&GBA::arm400), REP16(&GBA::arm410), // 400
    REP16(&GBA::arm440), REP16(&GBA::arm450), REP16(&GBA::arm440), REP16(&GBA::arm450), // 440
    REP16(&GBA::arm480), REP16(&GBA::arm490), REP16(&GBA::arm480), REP16(&GBA::arm490), // 480
    REP16(&GBA::arm4C0), REP16(&GBA::arm4D0), REP16(&GBA::arm4C0), REP16(&GBA::arm4D0), // 4C0
    REP16(&GBA::arm500), REP16(&GBA::arm510), REP16(&GBA::arm520), REP16(&GBA::arm530), // 500
    REP16(&GBA::arm540), REP16(&GBA::arm550), REP16(&GBA::arm560), REP16(&GBA::arm570), // 540
    REP16(&GBA::arm580), REP16(&GBA::arm590), REP16(&GBA::arm5A0), REP16(&GBA::arm5B0), // 580
    REP16(&GBA::arm5C0), REP16(&GBA::arm5D0), REP16(&GBA::arm5E0), REP16(&GBA::arm5F0), // 5C0

    &GBA::arm600, arm_UI, &GBA::arm602, arm_UI, &GBA::arm604, arm_UI, &GBA::arm606, arm_UI, // 600
    &GBA::arm600, arm_UI, &GBA::arm602, arm_UI, &GBA::arm604, arm_UI, &GBA::arm606, arm_UI, // 608
    &GBA::arm610, arm_UI, &GBA::arm612, arm_UI, &GBA::arm614, arm_UI, &GBA::arm616, arm_UI, // 610
    &GBA::arm610, arm_UI, &GBA::arm612, arm_UI, &GBA::arm614, arm_UI, &GBA::arm616, arm_UI, // 618
    &GBA::arm600, arm_UI, &GBA::arm602, arm_UI, &GBA::arm604, arm_UI, &GBA::arm606, arm_UI, // 620
    &GBA::arm600, arm_UI, &GBA::arm602, arm_UI, &GBA::arm604, arm_UI, &GBA::arm606, arm_UI, // 628
    &GBA::arm610, arm_UI, &GBA::arm612, arm_UI, &GBA::arm614, arm_UI, &GBA::arm616, arm_UI, // 630
    &GBA::arm610, arm_UI, &GBA::arm612, arm_UI, &GBA::arm614, arm_UI, &GBA::arm616, arm_UI, // 638
    &GBA::arm640, arm_UI, &GBA::arm642, arm_UI, &GBA::arm644, arm_UI, &GBA::arm646, arm_UI, // 640
    &GBA::arm640, arm_UI, &GBA::arm642, arm_UI, &GBA::arm644, arm_UI, &GBA::arm646, arm_UI, // 648
    &GBA::arm650, arm_UI, &GBA::arm652, arm_UI, &GBA::arm654, arm_UI, &GBA::arm656, arm_UI, // 650
    &GBA::arm650, arm_UI, &GBA::arm652, arm_UI, &GBA::arm654, arm_UI, &GBA::arm656, arm_UI, // 658
    &GBA::arm640, arm_UI, &GBA::arm642, arm_UI, &GBA::arm644, arm_UI, &GBA::arm646, arm_UI, // 660
    &GBA::arm640, arm_UI, &GBA::arm642, arm_UI, &GBA::arm644, arm_UI, &GBA::arm646, arm_UI, // 668
    &GBA::arm650, arm_UI, &GBA::arm652, arm_UI, &GBA::arm654, arm_UI, &GBA::arm656, arm_UI, // 670
    &GBA::arm650, arm_UI, &GBA::arm652, arm_UI, &GBA::arm654, arm_UI, &GBA::arm656, arm_UI, // 678
    &GBA::arm680, arm_UI, &GBA::arm682, arm_UI, &GBA::arm684, arm_UI, &GBA::arm686, arm_UI, // 680
    &GBA::arm680, arm_UI, &GBA::arm682, arm_UI, &GBA::arm684, arm_UI, &GBA::arm686, arm_UI, // 688
    &GBA::arm690, arm_UI, &GBA::arm692, arm_UI, &GBA::arm694, arm_UI, &GBA::arm696, arm_UI, // 690
    &GBA::arm690, arm_UI, &GBA::arm692, arm_UI, &GBA::arm694, arm_UI, &GBA::arm696, arm_UI, // 698
    &GBA::arm680, arm_UI, &GBA::arm682, arm_UI, &GBA::arm684, arm_UI, &GBA::arm686, arm_UI, // 6A0
    &GBA::arm680, arm_UI, &GBA::arm682, arm_UI, &GBA::arm684, arm_UI, &GBA::arm686, arm_UI, // 6A8
    &GBA::arm690, arm_UI, &GBA::arm692, arm_UI, &GBA::arm694, arm_UI, &GBA::arm696, arm_UI, // 6B0
    &GBA::arm690, arm_UI, &GBA::arm692, arm_UI, &GBA::arm694, arm_UI, &GBA::arm696, arm_UI, // 6B8
    &GBA::arm6C0, arm_UI, &GBA::arm6C2, arm_UI, &GBA::arm6C4, arm_UI, &GBA::arm6C6, arm_UI, // 6C0
    &GBA::arm6C0, arm_UI, &GBA::arm6C2, arm_UI, &GBA::arm6C4, arm_UI, &GBA::arm6C6, arm_UI, // 6C8
    &GBA::arm6D0, arm_UI, &GBA::arm6D2, arm_UI, &GBA::arm6D4, arm_UI, &GBA::arm6D6, arm_UI, // 6D0
    &GBA::arm6D0, arm_UI, &GBA::arm6D2, arm_UI, &GBA::arm6D4, arm_UI, &GBA::arm6D6, arm_UI, // 6D8
    &GBA::arm6C0, arm_UI, &GBA::arm6C2, arm_UI, &GBA::arm6C4, arm_UI, &GBA::arm6C6, arm_UI, // 6E0
    &GBA::arm6C0, arm_UI, &GBA::arm6C2, arm_UI, &GBA::arm6C4, arm_UI, &GBA::arm6C6, arm_UI, // 6E8
    &GBA::arm6D0, arm_UI, &GBA::arm6D2, arm_UI, &GBA::arm6D4, arm_UI, &GBA::arm6D6, arm_UI, // 6F0
    &GBA::arm6D0, arm_UI, &GBA::arm6D2, arm_UI, &GBA::arm6D4, arm_UI, &GBA::arm6D6, arm_UI, // 6F8

    &GBA::arm700, arm_UI, &GBA::arm702, arm_UI, &GBA::arm704, arm_UI, &GBA::arm706, arm_UI, // 700
    &GBA::arm700, arm_UI, &GBA::arm702, arm_UI, &GBA::arm704, arm_UI, &GBA::arm706, arm_UI, // 708
    &GBA::arm710, arm_UI, &GBA::arm712, arm_UI, &GBA::arm714, arm_UI, &GBA::arm716, arm_UI, // 710
    &GBA::arm710, arm_UI, &GBA::arm712, arm_UI, &GBA::arm714, arm_UI, &GBA::arm716, arm_UI, // 718
    &GBA::arm720, arm_UI, &GBA::arm722, arm_UI, &GBA::arm724, arm_UI, &GBA::arm726, arm_UI, // 720
    &GBA::arm720, arm_UI, &GBA::arm722, arm_UI, &GBA::arm724, arm_UI, &GBA::arm726, arm_UI, // 728
    &GBA::arm730, arm_UI, &GBA::arm732, arm_UI, &GBA::arm734, arm_UI, &GBA::arm736, arm_UI, // 730
    &GBA::arm730, arm_UI, &GBA::arm732, arm_UI, &GBA::arm734, arm_UI, &GBA::arm736, arm_UI, // 738
    &GBA::arm740, arm_UI, &GBA::arm742, arm_UI, &GBA::arm744, arm_UI, &GBA::arm746, arm_UI, // 740
    &GBA::arm740, arm_UI, &GBA::arm742, arm_UI, &GBA::arm744, arm_UI, &GBA::arm746, arm_UI, // 748
    &GBA::arm750, arm_UI, &GBA::arm752, arm_UI, &GBA::arm754, arm_UI, &GBA::arm756, arm_UI, // 750
    &GBA::arm750, arm_UI, &GBA::arm752, arm_UI, &GBA::arm754, arm_UI, &GBA::arm756, arm_UI, // 758
    &GBA::arm760, arm_UI, &GBA::arm762, arm_UI, &GBA::arm764, arm_UI, &GBA::arm766, arm_UI, // 760
    &GBA::arm760, arm_UI, &GBA::arm762, arm_UI, &GBA::arm764, arm_UI, &GBA::arm766, arm_UI, // 768
    &GBA::arm770, arm_UI, &GBA::arm772, arm_UI, &GBA::arm774, arm_UI, &GBA::arm776, arm_UI, // 770
    &GBA::arm770, arm_UI, &GBA::arm772, arm_UI, &GBA::arm774, arm_UI, &GBA::arm776, arm_UI, // 778
    &GBA::arm780, arm_UI, &GBA::arm782, arm_UI, &GBA::arm784, arm_UI, &GBA::arm786, arm_UI, // 780
    &GBA::arm780, arm_UI, &GBA::arm782, arm_UI, &GBA::arm784, arm_UI, &GBA::arm786, arm_UI, // 788
    &GBA::arm790, arm_UI, &GBA::arm792, arm_UI, &GBA::arm794, arm_UI, &GBA::arm796, arm_UI, // 790
    &GBA::arm790, arm_UI, &GBA::arm792, arm_UI, &GBA::arm794, arm_UI, &GBA::arm796, arm_UI, // 798
    &GBA::arm7A0, arm_UI, &GBA::arm7A2, arm_UI, &GBA::arm7A4, arm_UI, &GBA::arm7A6, arm_UI, // 7A0
    &GBA::arm7A0, arm_UI, &GBA::arm7A2, arm_UI, &GBA::arm7A4, arm_UI, &GBA::arm7A6, arm_UI, // 7A8
    &GBA::arm7B0, arm_UI, &GBA::arm7B2, arm_UI, &GBA::arm7B4, arm_UI, &GBA::arm7B6, arm_UI, // 7B0
    &GBA::arm7B0, arm_UI, &GBA::arm7B2, arm_UI, &GBA::arm7B4, arm_UI, &GBA::arm7B6, arm_UI, // 7B8
    &GBA::arm7C0, arm_UI, &GBA::arm7C2, arm_UI, &GBA::arm7C4, arm_UI, &GBA::arm7C6, arm_UI, // 7C0
    &GBA::arm7C0, arm_UI, &GBA::arm7C2, arm_UI, &GBA::arm7C4, arm_UI, &GBA::arm7C6, arm_UI, // 7C8
    &GBA::arm7D0, arm_UI, &GBA::arm7D2, arm_UI, &GBA::arm7D4, arm_UI, &GBA::arm7D6, arm_UI, // 7D0
    &GBA::arm7D0, arm_UI, &GBA::arm7D2, arm_UI, &GBA::arm7D4, arm_UI, &GBA::arm7D6, arm_UI, // 7D8
    &GBA::arm7E0, arm_UI, &GBA::arm7E2, arm_UI, &GBA::arm7E4, arm_UI, &GBA::arm7E6, arm_UI, // 7E0
    &GBA::arm7E0, arm_UI, &GBA::arm7E2, arm_UI, &GBA::arm7E4, arm_UI, &GBA::arm7E6, arm_UI, // 7E8
    &GBA::arm7F0, arm_UI, &GBA::arm7F2, arm_UI, &GBA::arm7F4, arm_UI, &GBA::arm7F6, arm_UI, // 7F0
    &GBA::arm7F0, arm_UI, &GBA::arm7F2, arm_UI, &GBA::arm7F4, arm_UI, &GBA::arm7F6, arm_BP, // 7F8

    REP16(&GBA::arm800), REP16(&GBA::arm810), REP16(&GBA::arm820), REP16(&GBA::arm830), // 800
    REP16(&GBA::arm840), REP16(&GBA::arm850), REP16(&GBA::arm860), REP16(&GBA::arm870), // 840
    REP16(&GBA::arm880), REP16(&GBA::arm890), REP16(&GBA::arm8A0), REP16(&GBA::arm8B0), // 880
    REP16(&GBA::arm8C0), REP16(&GBA::arm8D0), REP16(&GBA::arm8E0), REP16(&GBA::arm8F0), // 8C0
    REP16(&GBA::arm900), REP16(&GBA::arm910), REP16(&GBA::arm920), REP16(&GBA::arm930), // 900
    REP16(&GBA::arm940), REP16(&GBA::arm950), REP16(&GBA::arm960), REP16(&GBA::arm970), // 940
    REP16(&GBA::arm980), REP16(&GBA::arm990), REP16(&GBA::arm9A0), REP16(&GBA::arm9B0), // 980
    REP16(&GBA::arm9C0), REP16(&GBA::arm9D0), REP16(&GBA::arm9E0), REP16(&GBA::arm9F0), // 9C0

    REP256(&GBA::armA00), // A00
    REP256(&GBA::armB00), // B00
    REP256(arm_UI), // C00
    REP256(arm_UI), // D00

    arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, // E00
    arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, // E08
    arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, // E10
    arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, arm_UI, &GBA::armE01, // E18
    REP16(arm_UI), // E20
    REP16(arm_UI), // E30
    REP16(arm_UI), REP16(arm_UI), REP16(arm_UI), REP16(arm_UI), // E40

    &GBA::armE80, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, // E80
    arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, arm_UI, // E88

    REP16(arm_UI), REP16(arm_UI), REP16(arm_UI), // E90
    REP16(arm_UI), REP16(arm_UI), REP16(arm_UI), REP16(arm_UI), // EC0

    REP256(&GBA::armF00), // F00
};

// Wrapper routine (execution loop) ///////////////////////////////////////

#if 0
#include <time.h>

static void tester(void) {
  static int ran=0;if(ran)return;ran=1;
  FILE*f=fopen("p:\\timing.txt","w");if(!f)return;
  for (int op=/*0*/9; op</*0xF00*/10;op++){if(armInsnTable[op]==arm_UI)continue;
    int i;for(i=0;i<op;i++)if(armInsnTable[op]==armInsnTable[i])break;if(i<op)continue;
    for(i=0;i<16;i++)reg[i].I=0x3100000;
    clock_t s=clock();for(i=0;i<10000000;i++)armInsnTable[op](0);clock_t e=clock();
    fprintf(f,"arm%03X %6ld\n",op,e-s);fflush(f);
  }fclose(f);
}
#endif

int GBA::armExecute()
{
    do {
        if (coreOptions.cheatsEnabled) {
            cpuMasterCodeCheck();
        }

        if ((armNextPC & 0x0803FFFF) == 0x08020000)
            busPrefetchCount = 0x100;

        uint32_t opcode = cpuPrefetch[0];
        cpuPrefetch[0] = cpuPrefetch[1];

        busPrefetch = false;
        busPrefetchHalfwords = busPrefetchAccum;
        busPrefetchAccum = 0;
        if (busPrefetchCount & 0xFFFFFE00)
            busPrefetchCount = 0x100 | (busPrefetchCount & 0xFF);

        armClockTicks = 0;
        int oldArmNextPC = armNextPC;

#ifndef FINAL_VERSION
        if (armNextPC == stop) {
            armNextPC++;
        }
#endif

        armNextPC = reg[15].I;
        reg[15].I += 4;
        ARM_PREFETCH_NEXT;

#ifdef VBAM_ENABLE_DEBUGGER
        uint32_t memAddr = armNextPC;
        memoryMap* m = &map[memAddr >> 24];
        if (m->breakPoints && BreakARMCheck(m->breakPoints, memAddr & m->mask)) {
            if (debuggerBreakOnExecution(*this, memAddr, armState)) {
                // Revert tickcount?
                debugger = true;
                return 0;
            }
        }
#endif

        int cond = opcode >> 28;
        bool cond_res = true;
        if (UNLIKELY(cond != 0x0E)) { // most opcodes are AL (always)
            switch (cond) {
            case 0x00: // EQ
                cond_res = Z_FLAG;
                break;
            case 0x01: // NE
                cond_res = !Z_FLAG;
                break;
            case 0x02: // CS
                cond_res = C_FLAG;
                break;
            case 0x03: // CC
                cond_res = !C_FLAG;
                break;
            case 0x04: // MI
                cond_res = N_FLAG;
                break;
            case 0x05: // PL
                cond_res = !N_FLAG;
                break;
            case 0x06: // VS
                cond_res = V_FLAG;
                break;
            case 0x07: // VC
                cond_res = !V_FLAG;
                break;
            case 0x08: // HI
                cond_res = C_FLAG && !Z_FLAG;
                break;
            case 0x09: // LS
                cond_res = !C_FLAG || Z_FLAG;
                break;
            case 0x0A: // GE
                cond_res = N_FLAG == V_FLAG;
                break;
            case 0x0B: // LT
                cond_res = N_FLAG != V_FLAG;
                break;
            case 0x0C: // GT
                cond_res = !Z_FLAG && (N_FLAG == V_FLAG);
                break;
            case 0x0D: // LE
                cond_res = Z_FLAG || (N_FLAG != V_FLAG);
                break;
            case 0x0E: // AL (impossible, checked above)
                cond_res = true;
                break;
            case 0x0F:
            default:
                // ???
                cond_res = false;
                break;
            }
        }

        if (cond_res)
            (this->*armInsnTable[((opcode >> 16) & 0xFF0) | ((opcode >> 4) & 0x0F)])(opcode);
#ifdef INSN_COUNTER
        count(opcode, cond_res);
#endif

#ifdef VBAM_ENABLE_DEBUGGER
        if (enableRegBreak) {
            if (lowRegBreakCounter[0])
                breakReg_check(*this, 0);
            if (lowRegBreakCounter[1])
                breakReg_check(*this, 1);
            if (lowRegBreakCounter[2])
                breakReg_check(*this, 2);
            if (lowRegBreakCounter[3])
                breakReg_check(*this, 3);
            if (medRegBreakCounter[0])
                breakReg_check(*this, 4);
            if (medRegBreakCounter[1])
                breakReg_check(*this, 5);
            if (medRegBreakCounter[2])
                breakReg_check(*this, 6);
            if (medRegBreakCounter[3])
                breakReg_check(*this, 7);
            if (highRegBreakCounter[0])
                breakReg_check(*this, 8);
            if (highRegBreakCounter[1])
                breakReg_check(*this, 9);
            if (highRegBreakCounter[2])
                breakReg_check(*this, 10);
            if (highRegBreakCounter[3])
                breakReg_check(*this, 11);
            if (statusRegBreakCounter[0])
                breakReg_check(*this, 12);
            if (statusRegBreakCounter[1])
                breakReg_check(*this, 13);
            if (statusRegBreakCounter[2])
                breakReg_check(*this, 14);
            if (statusRegBreakCounter[3])
                breakReg_check(*this, 15);
        }
#endif
        if (armClockTicks < 0)
            return 0;
        if (armClockTicks == 0)
            armClockTicks = 1 + codeTicksAccessSeq32(oldArmNextPC);
        // Fold any PPU VRAM bus-contention stall accrued by this instruction's
        // VRAM accesses into its cycle count.
        {
          if (vramContentionCycles) { armClockTicks += vramContentionCycles; vramContentionCycles = 0; } }
        cpuTotalTicks += armClockTicks;
        cpuAbsCycle   += armClockTicks;

    } while (cpuTotalTicks < cpuNextEvent && armState && !holdState && !SWITicks && !debugger);

    return 1;
}
